/* IDT setup, interrupt dispatch, exception reporting and kernel panic. */
#include "kernel.h"

typedef struct __attribute__((packed)) {
    uint16_t off_lo;
    uint16_t sel;
    uint8_t  ist;
    uint8_t  type;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t zero;
} IdtEntry;

typedef struct __attribute__((packed)) { uint16_t limit; uint64_t base; } DescPtr;

extern char isr_stubs[];            /* 256 stubs, 16 bytes apart (isr.S) */
static IdtEntry idt[256] __attribute__((aligned(16)));
static void (*irq_handlers[16])(void);

static void idt_set(int v, uint64_t h, uint8_t ist)
{
    idt[v].off_lo  = (uint16_t)(h & 0xFFFF);
    idt[v].sel     = SEL_KCODE;
    idt[v].ist     = ist;
    idt[v].type    = 0x8E;          /* present, DPL0, 64-bit interrupt gate (IF cleared) */
    idt[v].off_mid = (uint16_t)((h >> 16) & 0xFFFF);
    idt[v].off_hi  = (uint32_t)(h >> 32);
    idt[v].zero    = 0;
}

void idt_init(void)
{
    for (int i = 0; i < 256; i++) idt_set(i, (uint64_t)isr_stubs + (uint64_t)i * 16, 0);
    idt_set(8, (uint64_t)isr_stubs + 8 * 16, 1);   /* #DF runs on IST1 */
    DescPtr p = { sizeof(idt) - 1, (uint64_t)idt };
    __asm__ volatile("lidt %0" :: "m"(p) : "memory");
}

void irq_register(int irq, void (*fn)(void))
{
    if (irq < 0 || irq > 15) return;
    irq_handlers[irq] = fn;
    pic_unmask(irq);
}

/* ---- fatal error reporting ---- */
static const char *const exc_names[32] = {
    "Divide Error (#DE)", "Debug (#DB)", "Non-Maskable Interrupt", "Breakpoint (#BP)",
    "Overflow (#OF)", "Bound Range Exceeded (#BR)", "Invalid Opcode (#UD)", "Device Not Available (#NM)",
    "Double Fault (#DF)", "Coprocessor Overrun", "Invalid TSS (#TS)", "Segment Not Present (#NP)",
    "Stack-Segment Fault (#SS)", "General Protection Fault (#GP)", "Page Fault (#PF)", "Reserved",
    "x87 Floating-Point (#MF)", "Alignment Check (#AC)", "Machine Check (#MC)", "SIMD Floating-Point (#XM)",
    "Virtualization (#VE)", "Control Protection (#CP)", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor Injection", "VMM Communication", "Security (#SX)", "Reserved",
};

static volatile int panic_depth;

void halt_forever(void)
{
    cli();
    for (;;) __asm__ volatile("hlt");
}

/* After a fatal error: wait for any key (PS/2 or serial) and reboot. Polls the hardware
 * directly, because interrupts are off and the normal input path may be what broke. */
static void panic_wait_and_reboot(void)
{
    kprintf("\nSystem halted. Press any key to reboot.\n");
    for (;;) {
        if (inb(0x64) & 1) {
            uint8_t sc = inb(0x60);
            if (!(sc & 0x80) && sc != 0xE0 && sc != 0xE1) kreboot();
        }
        if (serial_present && (inb(0x3F8 + 5) & 1)) { (void)inb(0x3F8); kreboot(); }
        __asm__ volatile("pause");
    }
}

static void print_backtrace(uint64_t rip, uint64_t rbp)
{
    uint64_t kbase = boot_info()->kernel_base;
    kprintf("Backtrace (offsets into KERNEL.ELF, use addr2line -e KERNEL.ELF):\n");
    kprintf("  #0 +0x%lx\n", (unsigned long)(rip - kbase));
    for (int i = 1; i < 12; i++) {
        if (rbp & 7 || !vmm_is_mapped(rbp, 16)) break;
        uint64_t ret = ((uint64_t *)rbp)[1];
        uint64_t next = ((uint64_t *)rbp)[0];
        if (ret < kbase || ret >= kbase + boot_info()->kernel_size) break;
        kprintf("  #%d +0x%lx\n", i, (unsigned long)(ret - kbase));
        if (next <= rbp) break;
        rbp = next;
    }
}

static void begin_panic(void)
{
    cli();
    if (++panic_depth > 1) {
        serial_write("\n*** recursive fault during panic ***\n", 38);
        halt_forever();
    }
    con_set_color(0xFFFFFF, 0x7A1020);
}

static void exception(Frame *f)
{
    begin_panic();
    uint64_t v = f->vector;
    kprintf("\n\n*** KERNEL PANIC: %s ***\n", v < 32 ? exc_names[v] : "?");
    kprintf("vector=%lu error=0x%lx", (unsigned long)v, (unsigned long)f->error);
    if (v == 14) {
        uint64_t e = f->error;
        kprintf("  [%s %s%s%s%s] cr2=0x%lx", (e & 2) ? "write to" : "read from",
                (e & 1) ? "protected page" : "unmapped page", (e & 4) ? ", user" : "",
                (e & 8) ? ", reserved-bit" : "", (e & 16) ? ", instruction fetch" : "",
                (unsigned long)read_cr2());
    }
    kprintf("\n");
    kprintf("RIP=%016lx CS=%04lx RFLAGS=%08lx\n", (unsigned long)f->rip, (unsigned long)f->cs, (unsigned long)f->rflags);
    kprintf("RSP=%016lx SS=%04lx\n", (unsigned long)f->rsp, (unsigned long)f->ss);
    kprintf("RAX=%016lx RBX=%016lx RCX=%016lx\n", (unsigned long)f->rax, (unsigned long)f->rbx, (unsigned long)f->rcx);
    kprintf("RDX=%016lx RSI=%016lx RDI=%016lx\n", (unsigned long)f->rdx, (unsigned long)f->rsi, (unsigned long)f->rdi);
    kprintf("RBP=%016lx R8 =%016lx R9 =%016lx\n", (unsigned long)f->rbp, (unsigned long)f->r8, (unsigned long)f->r9);
    kprintf("R10=%016lx R11=%016lx R12=%016lx\n", (unsigned long)f->r10, (unsigned long)f->r11, (unsigned long)f->r12);
    kprintf("R13=%016lx R14=%016lx R15=%016lx\n", (unsigned long)f->r13, (unsigned long)f->r14, (unsigned long)f->r15);
    kprintf("CR0=%08lx CR2=%016lx CR3=%016lx CR4=%08lx\n", (unsigned long)read_cr0(), (unsigned long)read_cr2(),
            (unsigned long)read_cr3(), (unsigned long)read_cr4());
    print_backtrace(f->rip, f->rbp);
    panic_wait_and_reboot();
    halt_forever();
}

void kpanic(const char *fmt, ...)
{
    begin_panic();
    kprintf("\n\n*** KERNEL PANIC: ");
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
    kprintf(" ***\n");
    uint64_t rbp;
    __asm__ volatile("movq %%rbp, %0" : "=r"(rbp));
    print_backtrace((uint64_t)__builtin_return_address(0), rbp);
    panic_wait_and_reboot();
    halt_forever();
}

/* ---- dispatch (called from isr_common; returns the frame to resume) ---- */
Frame *isr_dispatch(Frame *f)
{
    uint64_t v = f->vector;

    if (v < 32) {
        exception(f);
        return f;
    }
    if (v >= VEC_IRQ0 && v < VEC_IRQ0 + 16) {
        int irq = (int)(v - VEC_IRQ0);
        if ((irq == 7 || irq == 15) && pic_is_spurious(irq)) return f;
        Frame *next = f;
        if (irq == 0) {
            g_ticks++;
            con_tick();
            if (sched_active()) next = sched_switch(f, true);
        } else if (irq_handlers[irq]) {
            irq_handlers[irq]();
        }
        pic_eoi(irq);
        return next;
    }
    if (v == VEC_YIELD) return sched_switch(f, false);
    if (v == 0xFF) return f;   /* APIC spurious vector */

    klog("unexpected interrupt vector %lu ignored", (unsigned long)v);
    return f;
}
