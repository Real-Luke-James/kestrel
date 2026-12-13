/*
 * Physical memory manager.
 * Only EfiConventionalMemory at or above 1 MiB is ever handed out. Everything
 * else (loader image, firmware, ACPI, MMIO, runtime services) stays untouched,
 * which is what keeps the kernel image, BootInfo, memory map and page tables
 * safe without any bookkeeping.
 */
#include "kernel.h"

#define PMM_FLOOR      (1 * MiB)
#define PMM_MAX_BYTES  (1024 * GiB)

static uint64_t *bitmap;           /* 1 bit per page, 1 = used */
static uint64_t max_pfn;           /* pages tracked: [0, max_pfn) */
static uint64_t managed_pages;     /* conventional pages above the floor */
static uint64_t free_count;
static uint64_t hint;              /* next-fit search start */
static const BootInfo *g_bi;

static inline bool bit_test(uint64_t i) { return (bitmap[i >> 6] >> (i & 63)) & 1; }
static inline void bit_set(uint64_t i)  { bitmap[i >> 6] |= 1ULL << (i & 63); }
static inline void bit_clr(uint64_t i)  { bitmap[i >> 6] &= ~(1ULL << (i & 63)); }

const char *mem_type_name(uint32_t t)
{
    static const char *names[MEM_TYPE_COUNT] = {
        "Reserved", "LoaderCode", "LoaderData", "BootCode", "BootData", "RuntimeCode",
        "RuntimeData", "Conventional", "Unusable", "ACPI-Reclaim", "ACPI-NVS", "MMIO",
        "MMIO-Port", "PAL-Code", "Persistent", "Unaccepted",
    };
    return t < MEM_TYPE_COUNT ? names[t] : "Unknown";
}

#define FOR_EACH_DESC(bi, d) \
    for (const uint8_t *_p = (const uint8_t *)(bi)->mmap, *_e = _p + (bi)->mmap_size; \
         _p + sizeof(MemDesc) <= _e && ((d) = (const MemDesc *)_p, 1); _p += (bi)->mmap_desc_size)

void pmm_init(const BootInfo *bi)
{
    g_bi = bi;
    const MemDesc *d;

    uint64_t top = 0;
    FOR_EACH_DESC(bi, d) {
        if (d->type != MEM_CONVENTIONAL) continue;
        uint64_t end = d->phys_start + d->pages * PAGE_SIZE;
        if (end > top) top = end;
    }
    if (top > PMM_MAX_BYTES) top = PMM_MAX_BYTES;
    if (top <= PMM_FLOOR) kpanic("pmm: no usable memory above 1 MiB");

    max_pfn = top / PAGE_SIZE;
    uint64_t bitmap_bytes = ALIGN_UP((max_pfn + 7) / 8, PAGE_SIZE);
    uint64_t bitmap_pages = bitmap_bytes / PAGE_SIZE;

    /* Place the bitmap at the start of the first conventional region that fits. */
    uint64_t place = 0;
    FOR_EACH_DESC(bi, d) {
        if (d->type != MEM_CONVENTIONAL) continue;
        uint64_t s = d->phys_start < PMM_FLOOR ? PMM_FLOOR : d->phys_start;
        uint64_t e = d->phys_start + d->pages * PAGE_SIZE;
        if (e > s && e - s >= bitmap_bytes) { place = s; break; }
    }
    if (!place) kpanic("pmm: cannot place the %lu KiB bitmap", (unsigned long)(bitmap_bytes / KiB));

    bitmap = (uint64_t *)place;
    memset(bitmap, 0xFF, bitmap_bytes);

    FOR_EACH_DESC(bi, d) {
        if (d->type != MEM_CONVENTIONAL) continue;
        uint64_t s = d->phys_start < PMM_FLOOR ? PMM_FLOOR : d->phys_start;
        uint64_t e = d->phys_start + d->pages * PAGE_SIZE;
        if (e > top) e = top;
        for (uint64_t a = ALIGN_UP(s, PAGE_SIZE); a + PAGE_SIZE <= e; a += PAGE_SIZE) {
            bit_clr(a / PAGE_SIZE);
            managed_pages++;
            free_count++;
        }
    }
    for (uint64_t i = 0; i < bitmap_pages; i++) {   /* the bitmap itself */
        uint64_t pfn = place / PAGE_SIZE + i;
        if (pfn < max_pfn && !bit_test(pfn)) { bit_set(pfn); free_count--; }
    }
    hint = PMM_FLOOR / PAGE_SIZE;
}

uint64_t pmm_alloc_contig(size_t pages)
{
    if (!pages || pages > free_count) return 0;
    uint64_t fl = irq_save();
    uint64_t result = 0;
    uint64_t start = hint, run = 0, run_start = 0;
    /* Two passes: from the hint to the end, then from the floor to the hint. */
    for (int pass = 0; pass < 2 && !result; pass++) {
        uint64_t lo = pass == 0 ? start : PMM_FLOOR / PAGE_SIZE;
        uint64_t hi = pass == 0 ? max_pfn : (start + pages < max_pfn ? start + pages : max_pfn);
        run = 0;
        for (uint64_t i = lo; i < hi; i++) {
            if (bit_test(i)) { run = 0; continue; }
            if (run == 0) run_start = i;
            if (++run == pages) { result = run_start; break; }
        }
    }
    if (result) {
        for (uint64_t i = 0; i < pages; i++) bit_set(result + i);
        free_count -= pages;
        hint = result + pages < max_pfn ? result + pages : PMM_FLOOR / PAGE_SIZE;
    }
    irq_restore(fl);
    if (!result) return 0;
    uint64_t pa = result * PAGE_SIZE;
    memset((void *)pa, 0, pages * PAGE_SIZE);
    return pa;
}

uint64_t pmm_alloc_page(void) { return pmm_alloc_contig(1); }

void pmm_free_contig(uint64_t pa, size_t pages)
{
    uint64_t pfn = pa / PAGE_SIZE;
    if ((pa & (PAGE_SIZE - 1)) || pfn + pages > max_pfn || pfn < PMM_FLOOR / PAGE_SIZE)
        kpanic("pmm: bad free of %lx (%lu pages)", (unsigned long)pa, (unsigned long)pages);
    uint64_t fl = irq_save();
    for (uint64_t i = 0; i < pages; i++) {
        if (!bit_test(pfn + i)) kpanic("pmm: double free of page %lx", (unsigned long)((pfn + i) * PAGE_SIZE));
        bit_clr(pfn + i);
    }
    free_count += pages;
    if (pfn < hint) hint = pfn;
    irq_restore(fl);
}

void pmm_free_page(uint64_t pa) { pmm_free_contig(pa, 1); }

void pmm_stats(uint64_t *total_pages, uint64_t *free_pages)
{
    *total_pages = managed_pages;
    *free_pages = free_count;
}

/* True if [addr, addr+len) lies entirely inside ordinary RAM described by the memory map. */
bool pmm_range_is_ram(uint64_t addr, uint64_t len)
{
    if (!g_bi || len == 0 || addr + len < addr) return false;
    uint64_t pos = addr, end = addr + len;
    while (pos < end) {
        const MemDesc *d, *hit = NULL;
        FOR_EACH_DESC(g_bi, d) {
            if (d->type == MEM_MMIO || d->type == MEM_MMIO_PORT || d->type == MEM_UNUSABLE ||
                d->type == MEM_RESERVED) continue;
            uint64_t s = d->phys_start, e = s + d->pages * PAGE_SIZE;
            if (pos >= s && pos < e) { hit = d; break; }
        }
        if (!hit) return false;
        pos = hit->phys_start + hit->pages * PAGE_SIZE;
    }
    return true;
}
