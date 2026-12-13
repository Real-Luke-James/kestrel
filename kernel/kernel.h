/* Kestrel kernel - shared declarations. */
#ifndef KESTREL_KERNEL_H
#define KESTREL_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include "../include/bootinfo.h"

#define OS_NAME     "Kestrel"
#define OS_VERSION  "0.1.0"
#define HZ          100

#define SEL_KCODE   0x08
#define SEL_KDATA   0x10
#define SEL_TSS     0x18
#define VEC_IRQ0    32
#define VEC_YIELD   0x81

#define PAGE_SIZE   4096ULL
#define KiB         1024ULL
#define MiB         (1024ULL * KiB)
#define GiB         (1024ULL * MiB)
#define ALIGN_UP(x, a)   (((uint64_t)(x) + ((uint64_t)(a) - 1)) & ~((uint64_t)(a) - 1))
#define ALIGN_DOWN(x, a) ((uint64_t)(x) & ~((uint64_t)(a) - 1))
#define ARRAY_LEN(a)     (sizeof(a) / sizeof((a)[0]))

#define COL_FG      0xC8D3E0u
#define COL_BG      0x0B1220u

/* Register state pushed by the interrupt stubs (see isr.S). */
typedef struct Frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
} Frame;

/* ---- port I/O ---- */
static inline void outb(uint16_t p, uint8_t v)  { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint8_t  inb(uint16_t p) { uint8_t v;  __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }

/* ---- CPU ---- */
static inline void cli(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("sti" ::: "memory"); }
static inline uint64_t read_cr0(void) { uint64_t v; __asm__ volatile("movq %%cr0, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr2(void) { uint64_t v; __asm__ volatile("movq %%cr2, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr3(void) { uint64_t v; __asm__ volatile("movq %%cr3, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr4(void) { uint64_t v; __asm__ volatile("movq %%cr4, %0" : "=r"(v)); return v; }
static inline void write_cr3(uint64_t v) { __asm__ volatile("movq %0, %%cr3" :: "r"(v) : "memory"); }
static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static inline void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory");
}
static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}
/* Disable interrupts, returning the previous RFLAGS; pair with irq_restore(). */
static inline uint64_t irq_save(void)
{
    uint64_t f;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(f) :: "memory");
    return f;
}
static inline void irq_restore(uint64_t f)
{
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}

/* ---- util.c ---- */
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t n);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
size_t kstrlcpy(char *dst, const char *src, size_t n);
bool   parse_u64(const char *s, uint64_t *out);

/* ---- printf.c / log ---- */
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *fmt, va_list ap);
int  ksnprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int  kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kwrite(const char *s, size_t n);
void kwrite_nolog(const char *s, size_t n);
void klog_dump(void);
void klog_dump_console(void);
void kpanic(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void halt_forever(void) __attribute__((noreturn));

/* ---- serial.c ---- */
extern bool serial_present;
void serial_init(void);
void serial_write(const char *s, size_t n);
void serial_enable_rx(void);
int  serial_rx_pop(void);   /* next received byte or -1 */
void serial_irq(void);

/* ---- console.c ---- */
void con_init(const BootInfo *bi);
bool con_ready(void);
void con_write(const char *s, size_t n);
void con_set_color(uint32_t fg, uint32_t bg);
void con_get_size(uint32_t *cols, uint32_t *rows);
void con_get_pos(uint32_t *col, uint32_t *row);
void con_set_pos(uint32_t col, uint32_t row);
void con_clear(void);
void con_clear_eos(void);
void con_set_top_margin(uint32_t rows);
void con_put_at(uint32_t col, uint32_t row, const char *s, uint32_t fg, uint32_t bg);
void con_tick(void);
void con_info(uint32_t *w, uint32_t *h, uint32_t *scale, uint32_t *cols, uint32_t *rows, bool *shadow);

/* ---- cpu tables / interrupts ---- */
void gdt_init(void);
void idt_init(void);
void irq_register(int irq, void (*fn)(void));
Frame *isr_dispatch(Frame *f);
void pic_init(void);
void pic_unmask(int irq);
void pic_eoi(int irq);
bool pic_is_spurious(int irq);
void pit_init(uint32_t hz);
extern volatile uint64_t g_ticks;

/* ---- memory ---- */
void pmm_init(const BootInfo *bi);
uint64_t pmm_alloc_page(void);
uint64_t pmm_alloc_contig(size_t pages);
void pmm_free_page(uint64_t pa);
void pmm_free_contig(uint64_t pa, size_t pages);
void pmm_stats(uint64_t *total_pages, uint64_t *free_pages);
bool pmm_range_is_ram(uint64_t addr, uint64_t len);
const char *mem_type_name(uint32_t t);
void vmm_init(const BootInfo *bi);
bool vmm_is_mapped(uint64_t addr, uint64_t len);
void heap_init(void);
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void kfree(void *p);
void heap_stats(uint64_t *total, uint64_t *used, uint64_t *nblocks);

/* ---- input ---- */
enum {
    KEY_UP = 0x100, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
    KEY_DELETE, KEY_INSERT, KEY_PGUP, KEY_PGDN
};
void kbd_init(void);
void kbd_irq(void);
int  input_poll(void);   /* key code, or -1 if none */
int  input_getkey(void); /* blocks */

/* ---- scheduler ---- */
typedef enum { TS_UNUSED = 0, TS_READY, TS_RUNNING, TS_SLEEPING, TS_DEAD } TState;
typedef struct ThreadInfo {
    uint32_t id; char name[16]; TState state; uint64_t cpu_ticks; bool idle;
} ThreadInfo;
void sched_init(void);
int  thread_create(const char *name, void (*fn)(void *), void *arg);
void thread_exit(void) __attribute__((noreturn));
void thread_yield(void);
void sleep_ms(uint32_t ms);
Frame *sched_switch(Frame *f, bool from_tick);
int  thread_list(ThreadInfo *out, int max);
uint32_t thread_self_id(void);
bool sched_active(void);

/* ---- hardware info ---- */
typedef struct { uint16_t year; uint8_t month, day, hour, min, sec; } RtcTime;
void rtc_get(RtcTime *t);
void acpi_init(uint64_t rsdp);
void acpi_dump(void);
int  acpi_cpu_count(void);
void pci_dump(void);
void cpu_init(void);
void cpu_dump(void);
const char *cpu_brand(void);

/* ---- power / firmware ---- */
void power_init(const BootInfo *bi);
void kreboot(void) __attribute__((noreturn));
void kshutdown(void) __attribute__((noreturn));
void uefi_info(void);
const BootInfo *boot_info(void);

/* ---- shell ---- */
void shell_run(void) __attribute__((noreturn));

#endif
