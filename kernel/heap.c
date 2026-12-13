/* Kernel heap: address-ordered block list, first fit, split and coalesce.
 * Arenas come from the PMM; the heap grows on demand. Safe from any context
 * (interrupts are disabled while the block list is touched). */
#include "kernel.h"

#define MAGIC       0xB10CB10Cu
#define ALIGNMENT   16
#define MIN_SPLIT   32

typedef struct Block {
    uint32_t magic;
    uint32_t free;
    size_t size;                 /* payload bytes */
    struct Block *next, *prev;   /* address-ordered, across all arenas */
} Block;                         /* 32 bytes: payload stays 16-byte aligned */

static Block *head;
static uint64_t arena_total;

static void add_arena(uint64_t pa, size_t bytes)
{
    Block *b = (Block *)pa;
    b->magic = MAGIC;
    b->free = 1;
    b->size = bytes - sizeof(Block);
    b->next = b->prev = NULL;
    arena_total += bytes;

    if (!head || b < head) { b->next = head; if (head) head->prev = b; head = b; return; }
    Block *p = head;
    while (p->next && p->next < b) p = p->next;
    b->next = p->next;
    b->prev = p;
    if (p->next) p->next->prev = b;
    p->next = b;
}

static bool grow(size_t need)
{
    size_t bytes = ALIGN_UP(need + sizeof(Block), PAGE_SIZE);
    if (bytes < 1 * MiB) bytes = 1 * MiB;
    uint64_t pa = pmm_alloc_contig(bytes / PAGE_SIZE);
    if (!pa) {                                   /* retry with the bare minimum */
        bytes = ALIGN_UP(need + sizeof(Block), PAGE_SIZE);
        pa = pmm_alloc_contig(bytes / PAGE_SIZE);
        if (!pa) return false;
    }
    add_arena(pa, bytes);
    return true;
}

void heap_init(void)
{
    if (!grow(0)) kpanic("heap: cannot allocate the initial arena");
}

static void *alloc_locked(size_t n)
{
    for (Block *b = head; b; b = b->next) {
        if (b->magic != MAGIC) kpanic("heap corruption: bad magic at %p", (void *)b);
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(Block) + MIN_SPLIT) {
            Block *r = (Block *)((uint8_t *)(b + 1) + n);
            r->magic = MAGIC;
            r->free = 1;
            r->size = b->size - n - sizeof(Block);
            r->next = b->next;
            r->prev = b;
            if (b->next) b->next->prev = r;
            b->next = r;
            b->size = n;
        }
        b->free = 0;
        return b + 1;
    }
    return NULL;
}

void *kmalloc(size_t n)
{
    if (n == 0) n = 1;
    n = ALIGN_UP(n, ALIGNMENT);
    uint64_t fl = irq_save();
    void *p = alloc_locked(n);
    if (!p && grow(n)) p = alloc_locked(n);
    irq_restore(fl);
    return p;
}

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p) memset(p, 0, n);
    return p;
}

static bool adjacent(const Block *a, const Block *b)
{
    return (const uint8_t *)(a + 1) + a->size == (const uint8_t *)b;
}

void kfree(void *p)
{
    if (!p) return;
    uint64_t fl = irq_save();
    Block *b = (Block *)p - 1;
    if (b->magic != MAGIC) kpanic("kfree: bad pointer %p", p);
    if (b->free) kpanic("kfree: double free of %p", p);
    b->free = 1;
    if (b->next && b->next->free && adjacent(b, b->next)) {
        b->size += sizeof(Block) + b->next->size;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->free && adjacent(b->prev, b)) {
        b->prev->size += sizeof(Block) + b->size;
        b->prev->next = b->next;
        if (b->next) b->next->prev = b->prev;
    }
    irq_restore(fl);
}

void *krealloc(void *p, size_t n)
{
    if (!p) return kmalloc(n);
    Block *b = (Block *)p - 1;
    if (b->magic != MAGIC || b->free) kpanic("krealloc: bad pointer %p", p);
    if (b->size >= n) return p;
    void *q = kmalloc(n);
    if (!q) return NULL;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
}

void heap_stats(uint64_t *total, uint64_t *used, uint64_t *nblocks)
{
    uint64_t fl = irq_save();
    uint64_t u = 0, n = 0;
    for (Block *b = head; b; b = b->next) { n++; if (!b->free) u += b->size; }
    irq_restore(fl);
    *total = arena_total; *used = u; *nblocks = n;
}
