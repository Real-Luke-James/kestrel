/* 8259 PIC (remapped to vectors 32-47) and 8254 PIT (IRQ0 system tick). */
#include "kernel.h"

#define PIC1_CMD 0x20
#define PIC1_DAT 0x21
#define PIC2_CMD 0xA0
#define PIC2_DAT 0xA1

volatile uint64_t g_ticks;

void pic_init(void)
{
    outb(PIC1_CMD, 0x11); io_wait();   /* ICW1: init, expect ICW4 */
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DAT, VEC_IRQ0); io_wait();       /* ICW2: vector offsets */
    outb(PIC2_DAT, VEC_IRQ0 + 8); io_wait();
    outb(PIC1_DAT, 0x04); io_wait();   /* ICW3: slave on IRQ2 */
    outb(PIC2_DAT, 0x02); io_wait();
    outb(PIC1_DAT, 0x01); io_wait();   /* ICW4: 8086 mode */
    outb(PIC2_DAT, 0x01); io_wait();
    outb(PIC1_DAT, 0xFB);              /* mask everything except the cascade (IRQ2) */
    outb(PIC2_DAT, 0xFF);
}

void pic_unmask(int irq)
{
    uint16_t port = irq < 8 ? PIC1_DAT : PIC2_DAT;
    uint8_t bit = (uint8_t)(irq & 7);
    outb(port, (uint8_t)(inb(port) & ~(1u << bit)));
}

void pic_eoi(int irq)
{
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

/* IRQ7/IRQ15 can fire spuriously; the in-service register tells us. */
bool pic_is_spurious(int irq)
{
    uint16_t cmd = irq < 8 ? PIC1_CMD : PIC2_CMD;
    outb(cmd, 0x0B);                       /* read ISR */
    bool spurious = !(inb(cmd) & (1u << (irq & 7)));
    if (spurious && irq == 15) outb(PIC1_CMD, 0x20);   /* master saw the cascade IRQ */
    return spurious;
}

void pit_init(uint32_t hz)
{
    uint32_t div = 1193182u / hz;
    outb(0x43, 0x34);                      /* channel 0, lobyte/hibyte, mode 2 */
    outb(0x40, (uint8_t)(div & 0xFF));
    outb(0x40, (uint8_t)(div >> 8));
}
