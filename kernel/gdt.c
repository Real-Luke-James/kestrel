/* GDT with a 64-bit TSS. IST1 gives the double-fault handler its own stack. */
#include "kernel.h"

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} Tss;

typedef struct __attribute__((packed)) { uint16_t limit; uint64_t base; } DescPtr;

static uint64_t gdt[5] __attribute__((aligned(16)));
static Tss tss;
static uint8_t ist1_stack[16384] __attribute__((aligned(16)));

void gdt_init(void)
{
    uint64_t base = (uint64_t)&tss;
    uint64_t limit = sizeof(tss) - 1;

    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL;   /* 64-bit kernel code, DPL0 */
    gdt[2] = 0x00CF92000000FFFFULL;   /* kernel data, DPL0 */
    gdt[3] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
    gdt[4] = base >> 32;

    memset(&tss, 0, sizeof(tss));
    tss.ist[0] = (uint64_t)ist1_stack + sizeof(ist1_stack);
    tss.iomap_base = sizeof(tss);

    DescPtr p = { sizeof(gdt) - 1, (uint64_t)gdt };
    __asm__ volatile("lgdt %0" :: "m"(p) : "memory");
    __asm__ volatile(
        "pushq %[cs]\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw %[ds], %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :
        : [cs] "i"(SEL_KCODE), [ds] "i"(SEL_KDATA)
        : "rax", "memory");
    __asm__ volatile("ltr %%ax" :: "a"((uint16_t)SEL_TSS));
}
