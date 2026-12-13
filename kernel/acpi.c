/* ACPI table discovery (read-only): RSDP -> XSDT/RSDT -> tables; CPU count from the MADT. */
#include "kernel.h"

typedef struct __attribute__((packed)) {
    char sig[8]; uint8_t csum; char oem[6]; uint8_t rev; uint32_t rsdt; uint32_t len;
    uint64_t xsdt; uint8_t ecsum; uint8_t rsv[3];
} Rsdp;

typedef struct __attribute__((packed)) {
    char sig[4]; uint32_t len; uint8_t rev; uint8_t csum; char oem[6]; char oemtab[8];
    uint32_t oemrev; uint32_t crid; uint32_t crrev;
} Sdt;

static const Rsdp *rsdp;
static const Sdt *root;
static bool use_xsdt;
static int ntables, cpus;

static bool checksum_ok(const void *p, size_t n)
{
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++) s = (uint8_t)(s + ((const uint8_t *)p)[i]);
    return s == 0;
}

static const Sdt *table_at(int i)
{
    uint64_t addr = use_xsdt ? ((const uint64_t *)((const uint8_t *)root + sizeof(Sdt)))[i]
                             : ((const uint32_t *)((const uint8_t *)root + sizeof(Sdt)))[i];
    if (!addr || !vmm_is_mapped(addr, sizeof(Sdt))) return NULL;
    const Sdt *t = (const Sdt *)addr;
    if (t->len < sizeof(Sdt) || !vmm_is_mapped(addr, t->len)) return NULL;
    return t;
}

static void count_cpus(const Sdt *madt)
{
    const uint8_t *p = (const uint8_t *)madt + 44, *end = (const uint8_t *)madt + madt->len;
    while (p + 2 <= end && p[1] >= 2) {
        if (p[0] == 0 && p[1] >= 8 && (*(const uint32_t *)(p + 4) & 1)) cpus++;      /* local APIC */
        if (p[0] == 9 && p[1] >= 16 && (*(const uint32_t *)(p + 8) & 1)) cpus++;     /* x2APIC */
        p += p[1];
    }
}

void acpi_init(uint64_t pa)
{
    if (!pa || !vmm_is_mapped(pa, sizeof(Rsdp))) { klog("acpi: no RSDP provided by firmware"); return; }
    rsdp = (const Rsdp *)pa;
    if (memcmp(rsdp->sig, "RSD PTR ", 8) || !checksum_ok(rsdp, 20)) { klog("acpi: invalid RSDP"); rsdp = NULL; return; }

    uint64_t r = rsdp->rev >= 2 && rsdp->xsdt ? rsdp->xsdt : rsdp->rsdt;
    use_xsdt = rsdp->rev >= 2 && rsdp->xsdt;
    if (!r || !vmm_is_mapped(r, sizeof(Sdt))) { klog("acpi: root table unreachable"); rsdp = NULL; return; }
    root = (const Sdt *)r;
    if (root->len < sizeof(Sdt) || !vmm_is_mapped(r, root->len) || !checksum_ok(root, root->len)) {
        klog("acpi: %s has a bad length or checksum", use_xsdt ? "XSDT" : "RSDT");
        rsdp = NULL;
        return;
    }
    ntables = (int)((root->len - sizeof(Sdt)) / (use_xsdt ? 8 : 4));
    for (int i = 0; i < ntables; i++) {
        const Sdt *t = table_at(i);
        if (t && !memcmp(t->sig, "APIC", 4) && checksum_ok(t, t->len)) count_cpus(t);
    }
    klog("acpi: rev %u, %d tables via %s, %d CPU(s) in MADT", rsdp->rev, ntables, use_xsdt ? "XSDT" : "RSDT", cpus);
}

int acpi_cpu_count(void) { return cpus; }

void acpi_dump(void)
{
    if (!rsdp) { kprintf("No usable ACPI tables.\n"); return; }
    kprintf("RSDP @ 0x%lx  rev %u  OEM '%.6s'  root: %s\n", (unsigned long)(uint64_t)rsdp, rsdp->rev, rsdp->oem,
            use_xsdt ? "XSDT" : "RSDT");
    for (int i = 0; i < ntables; i++) {
        const Sdt *t = table_at(i);
        if (!t) { kprintf("  [%2d] <unreachable>\n", i); continue; }
        kprintf("  [%2d] %.4s  %6u bytes  rev %u  OEM '%.6s'  %s\n", i, t->sig, t->len, t->rev, t->oem,
                checksum_ok(t, t->len) ? "ok" : "BAD CHECKSUM");
    }
}
