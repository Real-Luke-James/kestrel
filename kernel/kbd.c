/*
 * Input: PS/2 keyboard (IRQ1, scancode set 1 via controller translation) and the
 * serial console (IRQ4), merged into one key stream. The serial side decodes the
 * ANSI escape sequences terminals send for arrows, Home/End and Delete.
 */
#include "kernel.h"

#define KQ_SIZE 128
static volatile int kq[KQ_SIZE];
static volatile uint32_t kq_head, kq_tail;

static bool shift, ctrl, alt, caps, numlock, ext;
static int skip;   /* bytes still to discard after an 0xE1 (Pause) prefix */

static const char map_lo[0x3A] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char map_hi[0x3A] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
};

static void kq_push(int k)
{
    uint32_t next = (kq_head + 1) % KQ_SIZE;
    if (next != kq_tail) { kq[kq_head] = k; kq_head = next; }
}

static int nav_key(uint8_t sc)
{
    switch (sc) {
    case 0x47: return KEY_HOME;   case 0x48: return KEY_UP;     case 0x49: return KEY_PGUP;
    case 0x4B: return KEY_LEFT;   case 0x4D: return KEY_RIGHT;  case 0x4F: return KEY_END;
    case 0x50: return KEY_DOWN;   case 0x51: return KEY_PGDN;   case 0x52: return KEY_INSERT;
    case 0x53: return KEY_DELETE; default: return 0;
    }
}

static void process_scancode(uint8_t sc)
{
    if (skip) { skip--; return; }
    if (sc == 0xE0) { ext = true; return; }
    if (sc == 0xE1) { skip = 5; return; }
    /* 0xFA/0xFE/0xFC are controller replies, 0x00/0xFF are overrun codes. (0xAA is a real key: Left-Shift release.) */
    if (sc == 0xFA || sc == 0xFE || sc == 0xFC || sc == 0x00 || sc == 0xFF) { ext = false; return; }

    bool release = sc & 0x80;
    sc &= 0x7F;
    bool was_ext = ext;
    ext = false;

    if (sc == 0x2A || sc == 0x36) { shift = !release; return; }
    if (sc == 0x1D) { ctrl = !release; return; }
    if (sc == 0x38) { alt = !release; return; }
    if (release) return;
    if (sc == 0x3A) { caps = !caps; return; }
    if (sc == 0x45) { numlock = !numlock; return; }

    int key = 0;
    if (was_ext) {
        key = nav_key(sc);
        if (!key && sc == 0x1C) key = '\n';
        if (!key && sc == 0x35) key = '/';
    } else if (sc >= 0x47 && sc <= 0x53 && sc != 0x4A && sc != 0x4E) {
        static const char kp[] = "789-456+1230.";
        key = numlock ? kp[sc - 0x47] : nav_key(sc);
    } else if (sc < sizeof(map_lo)) {
        char c = (shift ? map_hi : map_lo)[sc];
        if (caps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;
        if (ctrl && ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) c = (char)((c | 0x20) - 'a' + 1);
        key = (unsigned char)c;
    }
    if (key) kq_push(key);
}

void kbd_irq(void)
{
    for (int n = 0; n < 32; n++) {
        uint8_t st = inb(0x64);
        if (!(st & 1)) break;
        uint8_t sc = inb(0x60);
        if (st & 0x20) continue;        /* auxiliary (mouse) byte: ignore */
        process_scancode(sc);
    }
}

/* ---- controller setup (every wait is bounded; a missing controller is not fatal) ---- */
static bool wait_in_clear(void)
{
    for (int i = 0; i < 100000; i++) { if (!(inb(0x64) & 2)) return true; io_wait(); }
    return false;
}

static bool wait_out_full(void)
{
    for (int i = 0; i < 100000; i++) { if (inb(0x64) & 1) return true; io_wait(); }
    return false;
}

static void flush_output(void)
{
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) { (void)inb(0x60); io_wait(); }
}

static bool kbd_cmd(uint8_t b)
{
    for (int tries = 0; tries < 3; tries++) {
        if (!wait_in_clear()) return false;
        outb(0x60, b);
        if (!wait_out_full()) return false;
        uint8_t r = inb(0x60);
        if (r == 0xFA) return true;     /* ACK */
        if (r != 0xFE) return false;    /* 0xFE = resend */
    }
    return false;
}

void kbd_init(void)
{
    if (inb(0x64) == 0xFF) { klog("kbd: no PS/2 controller"); return; }
    flush_output();

    if (!wait_in_clear()) { klog("kbd: controller not responding"); return; }
    outb(0x64, 0x20);                                   /* read configuration byte */
    if (!wait_out_full()) { klog("kbd: no configuration byte"); return; }
    uint8_t cfg = inb(0x60);
    cfg |= 0x01;                                        /* IRQ1 on */
    cfg |= 0x40;                                        /* set-2 -> set-1 translation on */
    cfg &= (uint8_t)~0x10;                              /* keyboard clock enabled */
    wait_in_clear(); outb(0x64, 0x60);
    wait_in_clear(); outb(0x60, cfg);
    wait_in_clear(); outb(0x64, 0xAE);                  /* enable first port */

    bool ok = kbd_cmd(0xF0) && kbd_cmd(0x02);           /* scancode set 2 (translated to set 1) */
    ok = kbd_cmd(0xF4) && ok;                           /* enable scanning */
    flush_output();
    klog("kbd: PS/2 keyboard %s", ok ? "ready" : "enabled (no ack from device)");
    irq_register(1, kbd_irq);
}

/* ---- unified input stream ---- */
static int esc_state;              /* 0 normal, 1 got ESC, 2 got ESC [ or ESC O */
static int esc_num;
static uint64_t esc_tick;

static int serial_decode(void)
{
    for (;;) {
        if (esc_state == 1 && g_ticks - esc_tick > 5) { esc_state = 0; return 27; }   /* lone ESC */
        int c = serial_rx_pop();
        if (c < 0) return -1;
        if (esc_state == 0) {
            if (c == 27) { esc_state = 1; esc_tick = g_ticks; continue; }
            if (c == '\r') return '\n';
            if (c == 0x7F) return '\b';
            return c;
        }
        if (esc_state == 1) {
            if (c == '[' || c == 'O') { esc_state = 2; esc_num = 0; continue; }
            esc_state = 0;
            return c;
        }
        if (c >= '0' && c <= '9') { esc_num = esc_num * 10 + (c - '0'); continue; }
        if (c == ';') { continue; }
        esc_state = 0;
        switch (c) {
        case 'A': return KEY_UP;    case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT; case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;  case 'F': return KEY_END;
        case '~':
            switch (esc_num) {
            case 1: case 7: return KEY_HOME;   case 4: case 8: return KEY_END;
            case 3: return KEY_DELETE;         case 2: return KEY_INSERT;
            case 5: return KEY_PGUP;           case 6: return KEY_PGDN;
            default: break;
            }
            break;
        default: break;
        }
    }
}

int input_poll(void)
{
    uint64_t fl = irq_save();
    int k = -1;
    if (kq_tail != kq_head) { k = kq[kq_tail]; kq_tail = (kq_tail + 1) % KQ_SIZE; }
    irq_restore(fl);
    if (k >= 0) return k;
    return serial_decode();
}

/* Block until a key arrives. Waiting goes through the scheduler (one tick at a time), so
 * other threads run and idle time is really spent in the idle thread. */
int input_getkey(void)
{
    for (;;) {
        int k = input_poll();
        if (k >= 0) return k;
        if (sched_active()) sleep_ms(1);
        else __asm__ volatile("sti; hlt" ::: "memory");
    }
}
