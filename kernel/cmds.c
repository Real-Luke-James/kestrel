/* Command table and the basic shell commands. */
#include "shell.h"

static int cmd_help(int argc, char **argv);

static int cmd_clear(int argc, char **argv)
{
    (void)argc; (void)argv;
    con_clear();
    if (!con_ready()) kprintf("\x1b[2J\x1b[H");
    return 0;
}

static int cmd_echo(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) kprintf("%s%s", i > 1 ? " " : "", argv[i]);
    kprintf("\n");
    return 0;
}

static int cmd_version(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("%s %s (x86_64, UEFI boot) built %s %s\n", OS_NAME, OS_VERSION, __DATE__, __TIME__);
    return 0;
}

static int cmd_uptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint64_t s = g_ticks / HZ;
    kprintf("up %lu day(s), %02lu:%02lu:%02lu  (%lu ticks at %d Hz)\n", (unsigned long)(s / 86400),
            (unsigned long)(s / 3600 % 24), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60),
            (unsigned long)g_ticks, HZ);
    return 0;
}

static int cmd_date(int argc, char **argv)
{
    (void)argc; (void)argv;
    RtcTime t;
    rtc_get(&t);
    kprintf("%04u-%02u-%02u %02u:%02u:%02u  (hardware RTC, usually UTC)\n", t.year, t.month, t.day, t.hour, t.min, t.sec);
    return 0;
}

static int cmd_history(int argc, char **argv)
{
    (void)argc; (void)argv;
    shell_history_print();
    return 0;
}

static int cmd_sleep(int argc, char **argv)
{
    uint64_t n;
    if (argc != 2 || !parse_u64(argv[1], &n) || n > 3600) { kprintf("usage: sleep <seconds 0-3600>\n"); return 1; }
    if (!sched_active()) { kprintf("sleep: the timer is unavailable\n"); return 1; }
    sleep_ms((uint32_t)n * 1000);
    return 0;
}

static int cmd_dmesg(int argc, char **argv)
{
    (void)argc; (void)argv;
    klog_dump();
    return 0;
}

static int cmd_reboot(int argc, char **argv) { (void)argc; (void)argv; kreboot(); }
static int cmd_shutdown(int argc, char **argv) { (void)argc; (void)argv; kshutdown(); }

static int cmd_halt(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("System halted. Reset the machine to continue.\n");
    halt_forever();
}

const Command cmds_table[] = {
    { "help",     cmd_help,     "[command]", "list commands, or describe one" },
    { "clear",    cmd_clear,    "",          "clear the screen" },
    { "echo",     cmd_echo,     "[text...]", "print arguments" },
    { "version",  cmd_version,  "",          "kernel version and build time" },
    { "uptime",   cmd_uptime,   "",          "time since boot" },
    { "date",     cmd_date,     "",          "current date and time from the RTC" },
    { "mem",      cmd_mem,      "",          "physical memory and kernel heap usage" },
    { "memmap",   cmd_memmap,   "[-a]",      "UEFI memory map (-a: every region)" },
    { "cpuinfo",  cmd_cpuinfo,  "",          "CPU identification and features" },
    { "lspci",    cmd_lspci,    "",          "list PCI devices" },
    { "acpi",     cmd_acpi,     "",          "list ACPI tables" },
    { "fb",       cmd_fb,       "",          "framebuffer and console geometry" },
    { "uefi",     cmd_uefi,     "",          "firmware and UEFI runtime information" },
    { "ps",       cmd_ps,       "",          "list kernel threads" },
    { "demo",     cmd_demo,     "[count]",   "start a background thread that prints once a second" },
    { "sleep",    cmd_sleep,    "<seconds>", "sleep (other threads keep running)" },
    { "hexdump",  cmd_hexdump,  "<addr> [len]", "dump RAM (hex addresses start with 0x)" },
    { "heaptest", cmd_heaptest, "",          "stress-test the kernel heap" },
    { "dmesg",    cmd_dmesg,    "",          "show the kernel log" },
    { "history",  cmd_history,  "",          "show command history" },
    { "crash",    cmd_crash,    "<kind>",    "trigger a fatal fault to test the panic screen" },
    { "reboot",   cmd_reboot,   "",          "restart the machine (UEFI ResetSystem)" },
    { "shutdown", cmd_shutdown, "",          "power off (UEFI ResetSystem)" },
    { "poweroff", cmd_shutdown, "",          "alias for shutdown" },
    { "halt",     cmd_halt,     "",          "stop the CPU" },
};
const int cmds_count = (int)ARRAY_LEN(cmds_table);

static int cmd_help(int argc, char **argv)
{
    if (argc > 1) {
        for (int i = 0; i < cmds_count; i++) {
            if (!strcmp(argv[1], cmds_table[i].name)) {
                kprintf("%s %s\n  %s\n", cmds_table[i].name, cmds_table[i].usage, cmds_table[i].help);
                return 0;
            }
        }
        kprintf("help: no such command: %s\n", argv[1]);
        return 1;
    }
    kprintf("Commands (Tab completes, Up/Down recalls history):\n");
    for (int i = 0; i < cmds_count; i++) {
        char left[32];
        ksnprintf(left, sizeof(left), "%s %s", cmds_table[i].name, cmds_table[i].usage);
        kprintf("  \x1b[1;36m%-18s\x1b[0m %s\n", left, cmds_table[i].help);
    }
    return 0;
}
