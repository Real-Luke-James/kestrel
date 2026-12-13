/* Kestrel kernel entry: bring-up in dependency order, then run the shell. */
#include "kernel.h"

void kmain(const BootInfo *bi);

/* Read at runtime through a relocated data pointer: proves the loader applied relocations. */
static void (*volatile self_ptr)(const BootInfo *) = kmain;

static void status_render(void)
{
    uint32_t cols, rows;
    con_get_size(&cols, &rows);
    if (cols > 255) cols = 255;

    RtcTime t;
    rtc_get(&t);
    uint64_t s = g_ticks / HZ, tp, fp;
    pmm_stats(&tp, &fp);

    char left[64], right[96], line[256];
    ksnprintf(left, sizeof left, " %s %s", OS_NAME, OS_VERSION);
    ksnprintf(right, sizeof right, "up %lu:%02lu:%02lu | %lu MiB free | %02u:%02u:%02u ", (unsigned long)(s / 3600),
              (unsigned long)(s / 60 % 60), (unsigned long)(s % 60), (unsigned long)(fp * PAGE_SIZE / MiB), t.hour, t.min, t.sec);
    memset(line, ' ', cols);
    line[cols] = 0;
    size_t ll = strlen(left), rl = strlen(right);
    if (ll > cols) ll = cols;
    memcpy(line, left, ll);
    if (rl < cols && cols - rl > ll) memcpy(line + (cols - rl), right, rl);
    con_put_at(0, 0, line, 0xFFFFFF, 0x1F4E99);
}

static void status_thread(void *arg)
{
    (void)arg;
    for (;;) {
        status_render();
        sleep_ms(1000);
    }
}

/* Wait (bounded) for the PIT to deliver ticks. Without them the scheduler and sleeping would hang. */
static bool timer_works(void)
{
    for (uint32_t i = 0; i < 3000000 && g_ticks < 2; i++) io_wait();
    return g_ticks >= 2;
}

static void banner(void)
{
    static const char *const art[] = {
        " _  __         _            _ ",
        "| |/ /___  ___| |_ _ __ ___| |",
        "| ' // _ \\/ __| __| '__/ _ \\ |",
        "| . \\  __/\\__ \\ |_| | |  __/ |",
        "|_|\\_\\___||___/\\__|_|  \\___|_|",
    };
    kprintf("\n\x1b[1;36m");
    for (size_t i = 0; i < ARRAY_LEN(art); i++) kprintf("  %s\n", art[i]);
    kprintf("\x1b[0m\n  \x1b[1m%s %s\x1b[0m - a small UEFI operating system for x86-64\n", OS_NAME, OS_VERSION);
    kprintf("  Type \x1b[1;32mhelp\x1b[0m for commands.  Tab completes, Up/Down recalls history.\n\n");
}

void kmain(const BootInfo *bi)
{
    serial_init();
    power_init(bi);   /* remembers bi: needed by the panic path from here on */

    if (bi->magic != BOOTINFO_MAGIC) {
        serial_write("kestrel: bad BootInfo magic from loader\n", 40);
        halt_forever();
    }
    gdt_init();
    idt_init();
    klog("%s %s starting: UEFI %u.%u.%u, firmware '%s'", OS_NAME, OS_VERSION, bi->uefi_revision >> 16,
         (bi->uefi_revision & 0xFFFF) / 10, (bi->uefi_revision & 0xFFFF) % 10, bi->fw_vendor);
    klog("loader: kernel image at 0x%lx (%lu KiB)", (unsigned long)bi->kernel_base, (unsigned long)(bi->kernel_size / KiB));
    if ((uint64_t)self_ptr != (uint64_t)&kmain) kpanic("kernel relocation check failed");

    pmm_init(bi);
    uint64_t tp, fp;
    pmm_stats(&tp, &fp);
    klog("pmm: %lu MiB usable RAM (%lu pages)", (unsigned long)(tp * PAGE_SIZE / MiB), (unsigned long)tp);

    vmm_init(bi);
    klog("vmm: kernel page tables active (identity map, page 0 unmapped)");
    heap_init();
    uint64_t ht, hu, hb;
    heap_stats(&ht, &hu, &hb);
    klog("heap: %lu KiB initial arena", (unsigned long)(ht / KiB));

    con_init(bi);
    if (con_ready()) {
        con_set_top_margin(1);
        con_set_pos(0, 1);
        uint32_t w, h, sc, c, r;
        bool sh;
        con_info(&w, &h, &sc, &c, &r, &sh);
        klog_dump_console();
        klog("console: %ux%u framebuffer, %ux%u text cells, scale x%u", w, h, c, r, sc);
        status_render();
    } else {
        klog("console: no framebuffer, serial only");
    }

    cpu_init();
    klog("cpu: %s", cpu_brand());
    pic_init();
    pit_init(HZ);
    pic_unmask(0);
    kbd_init();
    if (serial_present) {
        serial_enable_rx();
        irq_register(4, serial_irq);
        klog("serial: COM1 console, 115200 8N1");
    }
    acpi_init(bi->rsdp);
    sti();
    if (timer_works()) {
        sched_init();
        klog("timer: %d Hz tick, scheduler running", HZ);
        if (con_ready()) thread_create("status", status_thread, NULL);
    } else {
        klog("timer: no PIT ticks received; running without the scheduler (no threads, no sleep)");
    }

    banner();
    shell_run();
}
