/* kprintf and the kernel log. Output goes to: log ring, framebuffer console, serial. */
#include "kernel.h"

typedef void (*emit_fn)(void *ctx, char c);

static void emit_pad(emit_fn emit, void *ctx, char c, int n)
{
    while (n-- > 0) emit(ctx, c);
}

static void emit_number(emit_fn emit, void *ctx, uint64_t v, unsigned base, bool upper,
                        bool neg, bool left, bool zero, bool plus, bool space, bool alt,
                        int width, int prec)
{
    char digits[24];
    int nd = 0;
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    bool nonzero = v != 0;
    if (v == 0 && prec != 0) digits[nd++] = '0';
    while (v) { digits[nd++] = dig[v % base]; v /= base; }

    char prefix[3];
    int np = 0;
    if (neg) prefix[np++] = '-';
    else if (plus) prefix[np++] = '+';
    else if (space) prefix[np++] = ' ';
    if (alt && base == 16 && nonzero) { prefix[np++] = '0'; prefix[np++] = upper ? 'X' : 'x'; }

    int zeros = prec > nd ? prec - nd : 0;
    int total = np + zeros + nd;
    if (zero && !left && prec < 0 && width > total) { zeros += width - total; total = width; }
    int pad = width > total ? width - total : 0;

    if (!left) emit_pad(emit, ctx, ' ', pad);
    for (int i = 0; i < np; i++) emit(ctx, prefix[i]);
    emit_pad(emit, ctx, '0', zeros);
    while (nd > 0) emit(ctx, digits[--nd]);
    if (left) emit_pad(emit, ctx, ' ', pad);
}

static void fmt_core(emit_fn emit, void *ctx, const char *fmt, va_list ap)
{
    for (; *fmt; fmt++) {
        if (*fmt != '%') { emit(ctx, *fmt); continue; }
        fmt++;

        bool left = false, zero = false, plus = false, space = false, alt = false;
        for (;; fmt++) {
            if (*fmt == '-') left = true;
            else if (*fmt == '0') zero = true;
            else if (*fmt == '+') plus = true;
            else if (*fmt == ' ') space = true;
            else if (*fmt == '#') alt = true;
            else break;
        }
        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = true; width = -width; }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        }
        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; if (prec < 0) prec = -1; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        int lng = 0; /* >=1: 64-bit; -1: short; -2: char */
        for (;; fmt++) {
            if (*fmt == 'l') lng = lng < 1 ? 1 : lng + 1;
            else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') lng = 2;
            else if (*fmt == 'h') lng = lng > 0 ? lng : lng - 1;
            else break;
        }

        char conv = *fmt;
        if (!conv) break;
        switch (conv) {
        case '%':
            emit(ctx, '%');
            break;
        case 'c':
            if (!left) emit_pad(emit, ctx, ' ', width - 1);
            emit(ctx, (char)va_arg(ap, int));
            if (left) emit_pad(emit, ctx, ' ', width - 1);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = (int)strnlen(s, prec < 0 ? (size_t)-1 >> 1 : (size_t)prec);
            if (!left) emit_pad(emit, ctx, ' ', width - len);
            for (int i = 0; i < len; i++) emit(ctx, s[i]);
            if (left) emit_pad(emit, ctx, ' ', width - len);
            break;
        }
        case 'd':
        case 'i': {
            int64_t v;
            if (lng >= 1) v = va_arg(ap, long long);
            else if (lng == -1) v = (short)va_arg(ap, int);
            else if (lng <= -2) v = (signed char)va_arg(ap, int);
            else v = va_arg(ap, int);
            bool neg = v < 0;
            uint64_t mag = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
            emit_number(emit, ctx, mag, 10, false, neg, left, zero, plus, space, false, width, prec);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'p': {
            uint64_t v;
            unsigned base = conv == 'u' ? 10 : 16;
            if (conv == 'p') { v = (uint64_t)va_arg(ap, void *); alt = true; }
            else if (lng >= 1) v = va_arg(ap, unsigned long long);
            else if (lng == -1) v = (unsigned short)va_arg(ap, unsigned);
            else if (lng <= -2) v = (unsigned char)va_arg(ap, unsigned);
            else v = va_arg(ap, unsigned);
            if (conv == 'p' && v == 0) {
                emit_number(emit, ctx, 0, 16, false, false, left, zero, false, false, false, width, prec);
            } else {
                emit_number(emit, ctx, v, base, conv == 'X', false, left, zero, false, false,
                            alt && base == 16, width, prec);
            }
            break;
        }
        default:
            emit(ctx, '%');
            emit(ctx, conv);
            break;
        }
    }
}

/* ---- snprintf ---- */
typedef struct { char *buf; size_t cap, len; } SnCtx;

static void sn_emit(void *c, char ch)
{
    SnCtx *s = c;
    if (s->len + 1 < s->cap) s->buf[s->len] = ch;
    s->len++;
}

int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    SnCtx c = { buf, n, 0 };
    fmt_core(sn_emit, &c, fmt, ap);
    if (n) buf[c.len < n ? c.len : n - 1] = 0;
    return (int)c.len;
}

int ksnprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- kernel log ring ---- */
#define KLOG_SIZE 16384
static char klog_buf[KLOG_SIZE];
static size_t klog_start, klog_len;

static void klog_append(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (klog_len == KLOG_SIZE) { klog_start = (klog_start + 1) % KLOG_SIZE; klog_len--; }
        klog_buf[(klog_start + klog_len) % KLOG_SIZE] = s[i];
        klog_len++;
    }
}

void kwrite_nolog(const char *s, size_t n)
{
    uint64_t fl = irq_save();
    con_write(s, n);
    irq_restore(fl);
    serial_write(s, n);
}

void kwrite(const char *s, size_t n)
{
    uint64_t fl = irq_save();
    klog_append(s, n);
    con_write(s, n);
    irq_restore(fl);
    serial_write(s, n);
}

/* Replay the log ring: to console and serial (dmesg), or console only (early boot messages
 * that the serial port already received live). */
static void klog_replay(bool to_serial)
{
    char chunk[128];
    size_t pos = 0;
    for (;;) {
        uint64_t fl = irq_save();
        size_t len = klog_len, start = klog_start, n = 0;
        for (; n < sizeof(chunk) && pos + n < len; n++)
            chunk[n] = klog_buf[(start + pos + n) % KLOG_SIZE];
        irq_restore(fl);
        if (!n) break;
        if (to_serial) {
            kwrite_nolog(chunk, n);
        } else {
            fl = irq_save();
            con_write(chunk, n);
            irq_restore(fl);
        }
        pos += n;
    }
}

void klog_dump(void) { klog_replay(true); }
void klog_dump_console(void) { klog_replay(false); }

typedef struct { char buf[128]; size_t n; } OutCtx;

static void out_flush(OutCtx *o)
{
    if (o->n) { kwrite(o->buf, o->n); o->n = 0; }
}

static void out_emit(void *c, char ch)
{
    OutCtx *o = c;
    o->buf[o->n++] = ch;
    if (o->n == sizeof(o->buf)) out_flush(o);
}

void kvprintf(const char *fmt, va_list ap)
{
    OutCtx o = { .n = 0 };
    fmt_core(out_emit, &o, fmt, ap);
    out_flush(&o);
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

void klog(const char *fmt, ...)
{
    uint64_t t = g_ticks;
    kprintf("\x1b[90m[%4lu.%02lu]\x1b[0m ", (unsigned long)(t / HZ), (unsigned long)(t % HZ));
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
    kwrite("\n", 1);
}
