/* 16550 UART on COM1: 115200 8N1, polled TX, interrupt-driven RX. */
#include "kernel.h"

#define COM1 0x3F8
bool serial_present;

#define RXQ_SIZE 256
static volatile uint8_t rxq[RXQ_SIZE];
static volatile uint32_t rx_head, rx_tail;

/* Poll the line status register until any bit in `mask` is set (bounded). */
static bool wait_lsr(uint8_t mask, uint32_t polls)
{
    for (uint32_t i = 0; i < polls; i++)
        if (inb(COM1 + 5) & mask) return true;
    return false;
}

void serial_init(void)
{
    /* The firmware may still be shifting out its last characters. Let it finish (bounded)
     * before reprogramming the port, otherwise we truncate its output and confuse the probe. */
    wait_lsr(0x40, 200000);                      /* LSR.TEMT: transmitter completely empty */

    outb(COM1 + 1, 0x00);                        /* interrupts off */
    outb(COM1 + 3, 0x80);                        /* DLAB on */
    outb(COM1 + 0, 0x01);                        /* divisor 1 -> 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);                        /* 8 data bits, no parity, 1 stop */
    outb(COM1 + 2, 0xC7);                        /* enable + clear FIFOs */

    /* Probe 1: loopback. On real hardware the byte needs a character time to come back, so
     * wait for "data ready" instead of reading RBR immediately. */
    outb(COM1 + 4, 0x1E);
    outb(COM1 + 0, 0xAE);
    bool loop_ok = wait_lsr(0x01, 200000) && inb(COM1 + 0) == 0xAE;
    outb(COM1 + 4, 0x0F);                        /* normal operation, OUT2 set (needed for IRQs) */

    /* Probe 2: the scratch register exists on every 16550A-class UART. A missing port reads 0xFF. */
    outb(COM1 + 7, 0x5A);
    bool scratch_ok = inb(COM1 + 7) == 0x5A;
    outb(COM1 + 7, 0xA5);
    scratch_ok = scratch_ok && inb(COM1 + 7) == 0xA5;

    serial_present = loop_ok || scratch_ok;
    if (serial_present)
        while (inb(COM1 + 5) & 1) (void)inb(COM1);   /* discard stale receive data */
}

/* Polled transmit. The wait for "transmitter empty" is bounded; if the UART stops draining
 * (nobody reading the other end of a virtual port, a wedged device) we drop bytes quickly
 * instead of stalling the kernel, and resume the moment it drains again. Writing anyway
 * would only overrun the FIFO. */
static bool tx_stuck;

static void put_raw(uint8_t c)
{
    if (tx_stuck) {
        if (!(inb(COM1 + 5) & 0x20)) return;
        tx_stuck = false;
    }
    for (uint32_t i = 0; i < 1000000; i++) {
        if (inb(COM1 + 5) & 0x20) {        /* THR empty */
            outb(COM1, c);
            return;
        }
    }
    tx_stuck = true;
}

void serial_write(const char *s, size_t n)
{
    if (!serial_present) return;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n') put_raw('\r');
        put_raw((uint8_t)s[i]);
    }
}

void serial_enable_rx(void)
{
    if (!serial_present) return;
    while (inb(COM1 + 5) & 1) (void)inb(COM1);   /* drain */
    outb(COM1 + 1, 0x01);                        /* IRQ on received data */
}

void serial_irq(void)
{
    while (inb(COM1 + 5) & 1) {
        uint8_t c = inb(COM1);
        uint32_t next = (rx_head + 1) % RXQ_SIZE;
        if (next != rx_tail) { rxq[rx_head] = c; rx_head = next; }
    }
}

int serial_rx_pop(void)
{
    uint64_t fl = irq_save();
    int c = -1;
    if (rx_tail != rx_head) { c = rxq[rx_tail]; rx_tail = (rx_tail + 1) % RXQ_SIZE; }
    irq_restore(fl);
    return c;
}
