/* CPU identification via CPUID. */
#include "kernel.h"

static char vendor[13], brand[49];
static uint32_t max_leaf, max_ext;

void cpu_init(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    max_leaf = a;
    memcpy(vendor, &b, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4);
    vendor[12] = 0;
    cpuid(0x80000000u, 0, &a, &b, &c, &d);
    max_ext = a;
    if (max_ext >= 0x80000004u) {
        uint32_t regs[12];
        for (uint32_t i = 0; i < 3; i++)
            cpuid(0x80000002u + i, 0, &regs[i * 4], &regs[i * 4 + 1], &regs[i * 4 + 2], &regs[i * 4 + 3]);
        memcpy(brand, regs, 48);
        brand[48] = 0;
    } else {
        kstrlcpy(brand, "(unknown)", sizeof(brand));
    }
}

const char *cpu_brand(void)
{
    const char *p = brand;
    while (*p == ' ') p++;
    return p;
}

typedef struct { const char *name; uint8_t reg; uint8_t bit; } Feat;
enum { R_1D, R_1C, R_7B, R_EXD };

void cpu_dump(void)
{
    uint32_t a, b, c, d;
    kprintf("Vendor : %s\nBrand  : %s\n", vendor, cpu_brand());
    if (max_leaf >= 1) {
        cpuid(1, 0, &a, &b, &c, &d);
        uint32_t fam = (a >> 8) & 0xF, mod = (a >> 4) & 0xF;
        if (fam == 0xF) fam += (a >> 20) & 0xFF;
        if (fam == 0xF || fam == 6) mod += ((a >> 16) & 0xF) << 4;
        kprintf("Family : %u  Model: %u  Stepping: %u\n", fam, mod, a & 0xF);
    }
    int n = acpi_cpu_count();
    if (n > 0) kprintf("CPUs   : %d (from ACPI MADT; this kernel runs on the boot CPU only)\n", n);
    if (max_ext >= 0x80000008u) {
        cpuid(0x80000008u, 0, &a, &b, &c, &d);
        kprintf("Address: %u-bit physical, %u-bit virtual\n", a & 0xFF, (a >> 8) & 0xFF);
    }

    static const Feat feats[] = {
        {"fpu", R_1D, 0}, {"tsc", R_1D, 4}, {"msr", R_1D, 5}, {"pae", R_1D, 6}, {"apic", R_1D, 9},
        {"pat", R_1D, 16}, {"clflush", R_1D, 19}, {"mmx", R_1D, 23}, {"fxsr", R_1D, 24}, {"sse", R_1D, 25},
        {"sse2", R_1D, 26}, {"sse3", R_1C, 0}, {"pclmul", R_1C, 1}, {"ssse3", R_1C, 9}, {"fma", R_1C, 12},
        {"sse4.1", R_1C, 19}, {"sse4.2", R_1C, 20}, {"x2apic", R_1C, 21}, {"popcnt", R_1C, 23},
        {"aes", R_1C, 25}, {"xsave", R_1C, 26}, {"avx", R_1C, 28}, {"rdrand", R_1C, 30},
        {"hypervisor", R_1C, 31}, {"avx2", R_7B, 5}, {"bmi2", R_7B, 8}, {"nx", R_EXD, 20},
        {"1gb-pages", R_EXD, 26}, {"syscall", R_EXD, 11}, {"lm", R_EXD, 29},
    };
    uint32_t r1d = 0, r1c = 0, r7b = 0, rxd = 0;
    if (max_leaf >= 1) { cpuid(1, 0, &a, &b, &r1c, &r1d); }
    if (max_leaf >= 7) { cpuid(7, 0, &a, &r7b, &c, &d); }
    if (max_ext >= 0x80000001u) { cpuid(0x80000001u, 0, &a, &b, &c, &rxd); }
    kprintf("Flags  :");
    int col = 9;
    for (size_t i = 0; i < ARRAY_LEN(feats); i++) {
        uint32_t v = feats[i].reg == R_1D ? r1d : feats[i].reg == R_1C ? r1c : feats[i].reg == R_7B ? r7b : rxd;
        if (!((v >> feats[i].bit) & 1)) continue;
        int len = (int)strlen(feats[i].name) + 1;
        uint32_t cols, rows;
        con_get_size(&cols, &rows);
        if (col + len >= (int)cols) { kprintf("\n        "); col = 8; }
        kprintf(" %s", feats[i].name);
        col += len;
    }
    kprintf("\n");
}
