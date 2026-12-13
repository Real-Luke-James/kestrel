/* CMOS real-time clock. */
#include "kernel.h"

static uint8_t cmos_read(uint8_t reg)
{
    uint64_t fl = irq_save();          /* index/data port pair must not be interleaved */
    outb(0x70, reg);
    io_wait();
    uint8_t v = inb(0x71);
    irq_restore(fl);
    return v;
}

static bool updating(void) { return cmos_read(0x0A) & 0x80; }

typedef struct { uint8_t s, m, h, d, mo, y, c; } Raw;

static void read_raw(Raw *r)
{
    for (int i = 0; i < 100000 && updating(); i++) ;
    r->s = cmos_read(0x00); r->m = cmos_read(0x02); r->h = cmos_read(0x04);
    r->d = cmos_read(0x07); r->mo = cmos_read(0x08); r->y = cmos_read(0x09);
    r->c = cmos_read(0x32);
}

static uint8_t bcd(uint8_t v) { return (uint8_t)((v & 0x0F) + (v >> 4) * 10); }

void rtc_get(RtcTime *t)
{
    Raw a, b;
    int tries = 0;
    read_raw(&a);
    do { b = a; read_raw(&a); } while (tries++ < 5 &&
        (a.s != b.s || a.m != b.m || a.h != b.h || a.d != b.d || a.mo != b.mo || a.y != b.y));

    uint8_t regb = cmos_read(0x0B);
    bool pm = a.h & 0x80;
    a.h &= 0x7F;
    if (!(regb & 0x04)) {              /* BCD mode */
        a.s = bcd(a.s); a.m = bcd(a.m); a.h = bcd(a.h); a.d = bcd(a.d);
        a.mo = bcd(a.mo); a.y = bcd(a.y); a.c = bcd(a.c);
    }
    if (!(regb & 0x02) && pm) a.h = (uint8_t)((a.h + 12) % 24);   /* 12-hour clock */

    uint16_t century = (a.c >= 19 && a.c <= 21) ? a.c : 20;
    t->year = (uint16_t)(century * 100 + a.y);
    t->month = a.mo; t->day = a.d; t->hour = a.h; t->min = a.m; t->sec = a.s;
}
