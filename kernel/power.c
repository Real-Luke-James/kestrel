/* Reset and power-off through UEFI runtime services, with hardware fallbacks. */
#include "kernel.h"

typedef struct {
    uint8_t hdr[24];
    void *GetTime, *SetTime, *GetWakeupTime, *SetWakeupTime, *SetVirtualAddressMap, *ConvertPointer,
         *GetVariable, *GetNextVariableName, *SetVariable, *GetNextHighMonotonicCount;
    void (__attribute__((ms_abi)) *ResetSystem)(uint32_t type, uint64_t status, uint64_t size, void *data);
} EfiRuntime;

_Static_assert(offsetof(EfiRuntime, ResetSystem) == 0x68, "EFI_RUNTIME_SERVICES layout");

#define EFI_RESET_COLD     0
#define EFI_RESET_SHUTDOWN 2

static const BootInfo *g_bi;
static EfiRuntime *rt;

void power_init(const BootInfo *bi)
{
    g_bi = bi;
    if (bi->runtime_services && vmm_is_mapped(bi->runtime_services, sizeof(EfiRuntime)))
        rt = (EfiRuntime *)bi->runtime_services;
}

const BootInfo *boot_info(void) { return g_bi; }

void kreboot(void)
{
    kprintf("Rebooting...\n");
    cli();
    if (rt && rt->ResetSystem) rt->ResetSystem(EFI_RESET_COLD, 0, 0, NULL);
    for (int i = 0; i < 100000; i++) {            /* keyboard-controller reset line */
        if (!(inb(0x64) & 2)) break;
        io_wait();
    }
    outb(0x64, 0xFE);
    for (volatile int i = 0; i < 1000000; i++) ;
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) empty = { 0, 0 };
    __asm__ volatile("lidt %0; int3" :: "m"(empty));   /* triple fault */
    halt_forever();
}

void kshutdown(void)
{
    kprintf("Powering off...\n");
    cli();
    if (rt && rt->ResetSystem) rt->ResetSystem(EFI_RESET_SHUTDOWN, 0, 0, NULL);
    outw(0x604, 0x2000);       /* QEMU (q35 / newer PIIX4) ACPI PM1a_CNT */
    outw(0xB004, 0x2000);      /* older QEMU / Bochs */
    outw(0x4004, 0x3400);      /* VirtualBox */
    kprintf("It is now safe to turn off your computer.\n");
    halt_forever();
}

static void print_guid(const uint8_t *g)
{
    uint32_t d1 = *(const uint32_t *)g;
    uint16_t d2 = *(const uint16_t *)(g + 4), d3 = *(const uint16_t *)(g + 6);
    kprintf("%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", d1, d2, d3, g[8], g[9], g[10], g[11], g[12],
            g[13], g[14], g[15]);
}

void uefi_info(void)
{
    const BootInfo *bi = g_bi;
    uint32_t r = bi->uefi_revision;
    kprintf("Firmware : %s, revision 0x%x\n", bi->fw_vendor, bi->fw_revision);
    kprintf("UEFI spec: %u.%u.%u\n", r >> 16, (r & 0xFFFF) / 10, (r & 0xFFFF) % 10);
    kprintf("Runtime  : %s (ResetSystem at %p)\n", rt ? "available" : "unavailable",
            rt ? (void *)rt->ResetSystem : (void *)0);
    kprintf("Loader   : kernel image at 0x%lx, %lu KiB; boot services exited\n", (unsigned long)bi->kernel_base,
            (unsigned long)(bi->kernel_size / KiB));
    if (!bi->system_table || !vmm_is_mapped(bi->system_table, 0x78)) return;
    const uint8_t *st = (const uint8_t *)bi->system_table;
    uint64_t n = *(const uint64_t *)(st + 0x68);
    const uint8_t *ct = (const uint8_t *)*(const uint64_t *)(st + 0x70);
    if (!ct || n > 256 || !vmm_is_mapped((uint64_t)ct, n * 24)) return;
    kprintf("Configuration tables (%lu):\n", (unsigned long)n);
    static const struct { uint8_t g[16]; const char *name; } known[] = {
        { {0x71,0xe8,0x68,0x88,0xf1,0xe4,0xd3,0x11,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81}, "ACPI 2.0" },
        { {0x30,0x2d,0x9d,0xeb,0x88,0x2d,0xd3,0x11,0x9a,0x16,0x00,0x90,0x27,0x3f,0xc1,0x4d}, "ACPI 1.0" },
        { {0x31,0x2d,0x9d,0xeb,0x88,0x2d,0xd3,0x11,0x9a,0x16,0x00,0x90,0x27,0x3f,0xc1,0x4d}, "SMBIOS" },
        { {0x44,0x15,0xfd,0xf2,0x94,0x97,0x2e,0x4a,0x99,0x2e,0xe5,0xbb,0xcf,0x20,0xe3,0x94}, "SMBIOS 3" },
    };
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *e = ct + i * 24;
        const char *name = "";
        for (size_t k = 0; k < ARRAY_LEN(known); k++) if (!memcmp(e, known[k].g, 16)) name = known[k].name;
        kprintf("  ");
        print_guid(e);
        kprintf("  %s\n", name);
    }
}
