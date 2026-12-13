/*
 * Kernel page tables. Identity mapped with 2 MiB pages (4 KiB pages for the first
 * 2 MiB so page 0 can stay unmapped and NULL dereferences fault).
 *   - every 2 MiB chunk of the first 4 GiB is mapped, uncached unless RAM
 *   - every memory-map descriptor is mapped: RAM-like types write-back, MMIO uncached
 *   - the framebuffer is write-combining (PAT entry 1 reprogrammed)
 * Mapping everything the firmware described keeps UEFI runtime services usable.
 */
#include "kernel.h"

#define P_PRESENT 0x001ULL
#define P_RW      0x002ULL
#define P_PWT     0x008ULL
#define P_PCD     0x010ULL
#define P_PS      0x080ULL
#define ADDR_MASK 0x000FFFFFFFFFF000ULL
#define CHUNK     (2 * MiB)

#define MT_WB 0ULL
#define MT_WC P_PWT                 /* PAT index 1 (reprogrammed to write-combining) */
#define MT_UC (P_PCD | P_PWT)       /* PAT index 3 (uncacheable) */

static uint64_t *pml4;
static bool pat_wc;
static bool la57;      /* firmware enabled 5-level paging: keep its tables */

static uint64_t *new_table(void)
{
    uint64_t pa = pmm_alloc_page();   /* zeroed */
    if (!pa) kpanic("vmm: out of memory building page tables");
    return (uint64_t *)pa;
}

static uint64_t *next_level(uint64_t *table, unsigned idx)
{
    if (!(table[idx] & P_PRESENT)) table[idx] = (uint64_t)new_table() | P_PRESENT | P_RW;
    return (uint64_t *)(table[idx] & ADDR_MASK);
}

static void map_chunk(uint64_t pa, uint64_t mt)
{
    uint64_t *pdpt = next_level(pml4, (pa >> 39) & 511);
    uint64_t *pd = next_level(pdpt, (pa >> 30) & 511);
    pd[(pa >> 21) & 511] = pa | P_PRESENT | P_RW | P_PS | mt;
}

static void map_range(uint64_t start, uint64_t end, uint64_t mt)
{
    if (end <= start) return;
    for (uint64_t a = ALIGN_DOWN(start, CHUNK); a < end; a += CHUNK) map_chunk(a, mt);
}

static void pat_init(void)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    if (!(d & (1u << 16))) return;                      /* no PAT */
    uint64_t pat = rdmsr(0x277);
    pat = (pat & ~(0xFFULL << 8)) | (0x01ULL << 8);     /* PA1 = write-combining */
    wrmsr(0x277, pat);
    pat_wc = true;
}

static bool is_mmio(uint32_t t) { return t == MEM_MMIO || t == MEM_MMIO_PORT; }

/* Firmware may describe enormous PCI apertures above 4 GiB as reserved/MMIO. Nothing here ever
 * touches them, so only map non-RAM windows that are small (runtime-service MMIO, flash, ...). */
static bool worth_mapping(const MemDesc *d)
{
    if (!d->pages) return false;
    if (d->type != MEM_RESERVED && !is_mmio(d->type)) return true;      /* RAM-like: always */
    return d->phys_start < 4 * GiB || d->pages * PAGE_SIZE <= 1 * GiB;
}

void vmm_init(const BootInfo *bi)
{
    if (read_cr4() & (1ULL << 12)) {          /* CR4.LA57: our 4-level tables would be invalid */
        la57 = true;
        klog("vmm: 5-level paging is active; keeping the firmware's page tables");
        return;
    }
    pat_init();
    pml4 = new_table();

    map_range(0, 4 * GiB, MT_UC);                       /* holes default to uncached */

    const uint8_t *p = (const uint8_t *)bi->mmap, *e = p + bi->mmap_size;
    for (const uint8_t *q = p; q + sizeof(MemDesc) <= e; q += bi->mmap_desc_size) {
        const MemDesc *d = (const MemDesc *)q;
        if (worth_mapping(d) && is_mmio(d->type)) map_range(d->phys_start, d->phys_start + d->pages * PAGE_SIZE, MT_UC);
    }
    for (const uint8_t *q = p; q + sizeof(MemDesc) <= e; q += bi->mmap_desc_size) {
        const MemDesc *d = (const MemDesc *)q;
        if (worth_mapping(d) && !is_mmio(d->type)) map_range(d->phys_start, d->phys_start + d->pages * PAGE_SIZE, MT_WB);
    }
    if (bi->fb_base && bi->fb_size)
        map_range(bi->fb_base, bi->fb_base + bi->fb_size, pat_wc ? MT_WC : MT_UC);

    /* First 2 MiB with 4 KiB pages; page 0 stays unmapped. */
    map_chunk(0, MT_WB);
    uint64_t *pd0 = (uint64_t *)(((uint64_t *)(pml4[0] & ADDR_MASK))[0] & ADDR_MASK);
    uint64_t *pt = new_table();
    for (uint64_t i = 1; i < 512; i++) pt[i] = (i * PAGE_SIZE) | P_PRESENT | P_RW;
    pd0[0] = (uint64_t)pt | P_PRESENT | P_RW;

    __asm__ volatile("wbinvd" ::: "memory");            /* flush caches before memory types change */
    write_cr3((uint64_t)pml4);
}

static bool page_present(uint64_t va)
{
    if (la57) return va < (1ULL << 47);   /* best effort: we do not walk 5-level tables */
    if (va >> 48) return false;
    uint64_t *t = (uint64_t *)(read_cr3() & ADDR_MASK);
    uint64_t e = t[(va >> 39) & 511];
    if (!(e & P_PRESENT)) return false;
    t = (uint64_t *)(e & ADDR_MASK);
    e = t[(va >> 30) & 511];
    if (!(e & P_PRESENT)) return false;
    if (e & P_PS) return true;
    t = (uint64_t *)(e & ADDR_MASK);
    e = t[(va >> 21) & 511];
    if (!(e & P_PRESENT)) return false;
    if (e & P_PS) return true;
    t = (uint64_t *)(e & ADDR_MASK);
    return t[(va >> 12) & 511] & P_PRESENT;
}

bool vmm_is_mapped(uint64_t addr, uint64_t len)
{
    if (len == 0 || addr + len < addr) return false;
    for (uint64_t a = ALIGN_DOWN(addr, PAGE_SIZE); a < addr + len; a += PAGE_SIZE)
        if (!page_present(a)) return false;
    return true;
}
