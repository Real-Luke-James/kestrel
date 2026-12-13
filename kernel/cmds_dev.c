/* Developer commands: memory inspection, thread demo, heap self-test, fault injection. */
#include "shell.h"

int cmd_hexdump(int argc, char **argv)
{
    uint64_t addr, len = 128;
    if (argc < 2 || argc > 3 || !parse_u64(argv[1], &addr) || (argc == 3 && !parse_u64(argv[2], &len)) || !len || len > 4096) {
        kprintf("usage: hexdump <addr> [len 1-4096]   e.g. hexdump 0x%lx 64\n", (unsigned long)boot_info()->kernel_base);
        return 1;
    }
    if (!pmm_range_is_ram(addr, len) || !vmm_is_mapped(addr, len)) {
        kprintf("hexdump: 0x%lx..0x%lx is not ordinary mapped RAM; refusing to touch it\n", (unsigned long)addr, (unsigned long)(addr + len - 1));
        return 1;
    }
    const uint8_t *p = (const uint8_t *)addr;
    for (uint64_t off = 0; off < len; off += 8) {
        kprintf("%08lx ", (unsigned long)(addr + off));
        char asc[9] = {0};
        for (int i = 0; i < 8; i++) {
            if (off + (uint64_t)i < len) {
                uint8_t b = p[off + (uint64_t)i];
                kprintf(" %02x", b);
                asc[i] = (b >= 0x20 && b < 0x7F) ? (char)b : '.';
            } else {
                kprintf("   ");
                asc[i] = ' ';
            }
        }
        kprintf("  |%s|\n", asc);
    }
    return 0;
}

static void demo_thread(void *arg)
{
    int n = (int)(uintptr_t)arg;
    for (int i = 1; i <= n; i++) {
        sleep_ms(1000);
        kprintf("\x1b[35m[demo thread %u]\x1b[0m tick %d/%d\n", thread_self_id(), i, n);
    }
}

int cmd_demo(int argc, char **argv)
{
    uint64_t n = 5;
    if (argc > 2 || (argc == 2 && (!parse_u64(argv[1], &n) || n == 0 || n > 60))) { kprintf("usage: demo [count 1-60]\n"); return 1; }
    int id = thread_create("demo", demo_thread, (void *)(uintptr_t)n);
    if (id < 0) { kprintf("demo: cannot create thread\n"); return 1; }
    kprintf("started thread %d; it prints %lu line(s), one per second. Try 'ps'.\n", id, (unsigned long)n);
    return 0;
}

int cmd_heaptest(int argc, char **argv)
{
    (void)argc; (void)argv;
    enum { N = 200 };
    static void *ptr[N];
    static uint32_t sz[N];
    uint64_t t0, u0, b0, t1, u1, b1;
    heap_stats(&t0, &u0, &b0);

    uint32_t seed = 12345;
    for (int i = 0; i < N; i++) {
        seed = seed * 1103515245u + 12345u;
        sz[i] = 1 + (seed >> 16) % 3000;
        ptr[i] = kmalloc(sz[i]);
        if (!ptr[i]) { kprintf("heaptest: FAIL (allocation %d of %u bytes returned NULL)\n", i, sz[i]); return 1; }
        if ((uintptr_t)ptr[i] & 15) { kprintf("heaptest: FAIL (misaligned pointer)\n"); return 1; }
        memset(ptr[i], (int)(i & 0xFF), sz[i]);
    }
    for (int i = 0; i < N; i++) {
        const uint8_t *p = ptr[i];
        for (uint32_t k = 0; k < sz[i]; k++)
            if (p[k] != (uint8_t)(i & 0xFF)) { kprintf("heaptest: FAIL (block %d corrupted at +%u)\n", i, k); return 1; }
    }
    for (int i = 0; i < N; i += 2) { kfree(ptr[i]); ptr[i] = NULL; }
    for (int i = 1; i < N; i += 2) { kfree(ptr[i]); ptr[i] = NULL; }
    heap_stats(&t1, &u1, &b1);
    bool ok = u1 == u0 && b1 <= b0;
    kprintf("heaptest: %s  (%d blocks, in-use %lu -> %lu bytes, list %lu -> %lu blocks)\n", ok ? "PASS" : "FAIL", N,
            (unsigned long)u0, (unsigned long)u1, (unsigned long)b0, (unsigned long)b1);
    return ok ? 0 : 1;
}

int cmd_crash(int argc, char **argv)
{
    if (argc != 2) {
        kprintf("usage: crash <div0|ud|gp|pf|df|panic>\nDeliberately crashes the kernel to show the panic screen.\n");
        return 1;
    }
    const char *k = argv[1];
    kprintf("Triggering '%s'...\n", k);
    if (!strcmp(k, "div0")) {
        volatile uint64_t z = 0;
        __asm__ volatile("divq %0" :: "r"(z), "a"(1ULL), "d"(0ULL));
    } else if (!strcmp(k, "ud")) {
        __asm__ volatile("ud2");
    } else if (!strcmp(k, "gp")) {
        *(volatile uint64_t *)0x8000000000000000ULL = 1;      /* non-canonical address */
    } else if (!strcmp(k, "pf")) {
        *(volatile uint64_t *)0 = 1;                          /* page 0 is deliberately unmapped */
    } else if (!strcmp(k, "df")) {
        __asm__ volatile("xorl %%esp, %%esp; int3" ::: "memory");   /* unusable stack */
    } else if (!strcmp(k, "panic")) {
        kpanic("manual panic requested from the shell");
    } else {
        kprintf("crash: unknown kind '%s'\n", k);
        return 1;
    }
    return 0;
}
