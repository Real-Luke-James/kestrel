/* Read-only system information commands. */
#include "shell.h"

static void fmt_size(char *out, size_t n, uint64_t bytes)
{
    if (bytes >= GiB) ksnprintf(out, n, "%lu.%02lu GiB", (unsigned long)(bytes / GiB), (unsigned long)(bytes % GiB * 100 / GiB));
    else if (bytes >= MiB) ksnprintf(out, n, "%lu.%02lu MiB", (unsigned long)(bytes / MiB), (unsigned long)(bytes % MiB * 100 / MiB));
    else ksnprintf(out, n, "%lu KiB", (unsigned long)(bytes / KiB));
}

int cmd_mem(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint64_t tp, fp, ht, hu, hb;
    pmm_stats(&tp, &fp);
    heap_stats(&ht, &hu, &hb);
    char a[24], b[24], c[24];
    fmt_size(a, sizeof a, tp * PAGE_SIZE);
    fmt_size(b, sizeof b, (tp - fp) * PAGE_SIZE);
    fmt_size(c, sizeof c, fp * PAGE_SIZE);
    kprintf("Physical memory (usable RAM managed by the PMM)\n");
    kprintf("  total : %s  (%lu pages)\n  used  : %s\n  free  : %s  (%lu pages)\n", a, (unsigned long)tp, b, c, (unsigned long)fp);
    fmt_size(a, sizeof a, ht);
    fmt_size(b, sizeof b, hu);
    kprintf("Kernel heap\n  arenas: %s   in use: %s   blocks: %lu\n", a, b, (unsigned long)hb);
    return 0;
}

int cmd_memmap(int argc, char **argv)
{
    const BootInfo *bi = boot_info();
    bool all = argc > 1 && !strcmp(argv[1], "-a");
    uint64_t pages[MEM_TYPE_COUNT] = {0};
    uint64_t count = 0;

    if (all) kprintf("%-13s %-25s %10s\n", "type", "physical range", "size");
    for (const uint8_t *p = (const uint8_t *)bi->mmap, *e = p + bi->mmap_size; p + sizeof(MemDesc) <= e; p += bi->mmap_desc_size) {
        const MemDesc *d = (const MemDesc *)p;
        count++;
        if (d->type < MEM_TYPE_COUNT) pages[d->type] += d->pages;
        if (all) {
            char sz[24];
            fmt_size(sz, sizeof sz, d->pages * PAGE_SIZE);
            kprintf("%-13s %09lx-%09lx %10s\n", mem_type_name(d->type), (unsigned long)d->phys_start,
                    (unsigned long)(d->phys_start + d->pages * PAGE_SIZE - 1), sz);
        }
    }
    kprintf("%lu regions from the firmware, totals by type:\n", (unsigned long)count);
    for (int t = 0; t < MEM_TYPE_COUNT; t++) {
        if (!pages[t]) continue;
        char sz[24];
        fmt_size(sz, sizeof sz, pages[t] * PAGE_SIZE);
        kprintf("  %-13s %12s\n", mem_type_name((uint32_t)t), sz);
    }
    if (!all) kprintf("(use 'memmap -a' for every region)\n");
    return 0;
}

int cmd_cpuinfo(int argc, char **argv) { (void)argc; (void)argv; cpu_dump(); return 0; }
int cmd_lspci(int argc, char **argv) { (void)argc; (void)argv; pci_dump(); return 0; }
int cmd_acpi(int argc, char **argv) { (void)argc; (void)argv; acpi_dump(); return 0; }
int cmd_uefi(int argc, char **argv) { (void)argc; (void)argv; uefi_info(); return 0; }

int cmd_fb(int argc, char **argv)
{
    (void)argc; (void)argv;
    const BootInfo *bi = boot_info();
    if (!bi->fb_base) { kprintf("No framebuffer: running on the serial console only.\n"); return 0; }
    uint32_t w, h, scale, cols, rows;
    bool shadow;
    con_info(&w, &h, &scale, &cols, &rows, &shadow);
    kprintf("Framebuffer : %ux%u, stride %u px, 32 bpp at 0x%lx (%lu KiB)\n", bi->fb_width, bi->fb_height, bi->fb_stride,
            (unsigned long)bi->fb_base, (unsigned long)(bi->fb_size / KiB));
    kprintf("Pixel format: R=%08x G=%08x B=%08x\n", bi->fb_red_mask, bi->fb_green_mask, bi->fb_blue_mask);
    kprintf("Console     : %ux%u cells, font 8x8 scaled x%u, shadow buffer %s\n", cols, rows, scale, shadow ? "on" : "off");
    return 0;
}

int cmd_ps(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *const names[] = { "unused", "ready", "running", "sleeping", "dead" };
    ThreadInfo ti[32];
    int n = thread_list(ti, 32);
    kprintf("%4s %-12s %-9s %10s\n", "TID", "NAME", "STATE", "CPU (ms)");
    for (int i = 0; i < n; i++)
        kprintf("%4u %-12s %-9s %10lu\n", ti[i].id, ti[i].name, names[ti[i].state], (unsigned long)(ti[i].cpu_ticks * 1000 / HZ));
    return 0;
}
