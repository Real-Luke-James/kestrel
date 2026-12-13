/*
 * Framebuffer text console.
 *  - 8x8 font scaled by an integer factor chosen from the resolution
 *  - all drawing goes to a RAM shadow buffer and to the framebuffer; scrolling
 *    works in RAM and then streams the result out, so video memory is never read
 *  - minimal ANSI: SGR colours (0,1,7,22,27,30-37,39,40-47,49,90-97,100-107),
 *    ESC[J, ESC[K, ESC[H, ESC[A/B/C/D
 *  - rows above the "top margin" (the status bar) never scroll
 * Every public entry point runs with interrupts disabled, so the timer tick
 * (cursor blink) can never interleave with a half-finished update.
 */
#include "kernel.h"
#include "font8x8.h"

static const uint32_t vga_pal[16] = {
    0x000000, 0x3B7DD8, 0x3FB950, 0x2AA6B8, 0xE5534B, 0xB36BD8, 0xD29922, 0xB1BAC4,
    0x6E7681, 0x79B8FF, 0x56D364, 0x56D4DD, 0xFF7B72, 0xD2A8FF, 0xE3B341, 0xF0F6FC,
};
static const uint8_t ansi_to_vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

enum { ST_NORM, ST_ESC, ST_CSI };

static struct {
    uint32_t *fb, *back;
    uint32_t w, h, stride, scale, cw, ch, cols, rows, xoff, yoff, top;
    uint32_t cx, cy;
    uint32_t fg_rgb, bg_rgb, fg, bg;
    uint32_t sh[3], bits[3], cursor_mask;
    bool ready, shadow, blink_on, cursor_drawn, bold, reverse;
    int st, np, cur;
    bool have;
    int params[4];
    uint32_t blink_cnt;
} C;

/* ---- pixel helpers ---- */
static uint32_t pack(uint32_t rgb)
{
    uint32_t c[3] = { (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255 };
    uint32_t v = 0;
    for (int i = 0; i < 3; i++) {
        uint32_t b = C.bits[i];
        v |= (b >= 8 ? c[i] << (b - 8) : c[i] >> (8 - b)) << C.sh[i];
    }
    return v;
}

static void mask_info(uint32_t mask, uint32_t *shift, uint32_t *bits)
{
    uint32_t s = 0, b = 0;
    if (!mask) { *shift = 0; *bits = 0; return; }
    while (!((mask >> s) & 1)) s++;
    while (((mask >> (s + b)) & 1) && s + b < 32) b++;
    *shift = s;
    *bits = b;
}

static inline void fb_sync(void) { __asm__ volatile("sfence" ::: "memory"); }

static inline void fill32(uint32_t *p, uint32_t v, size_t n)
{
    __asm__ volatile("rep stosl" : "+D"(p), "+c"(n) : "a"(v) : "memory");
}

static inline void copy32(uint32_t *d, const uint32_t *s, size_t n)
{
    __asm__ volatile("rep movsl" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
}

/* Copy whole scanlines [y0, y1) from the shadow to the framebuffer. */
static void flush_lines(uint32_t y0, uint32_t y1)
{
    if (!C.shadow || y1 <= y0) return;
    copy32(C.fb + (size_t)y0 * C.stride, C.back + (size_t)y0 * C.stride, (size_t)(y1 - y0) * C.stride);
}

static void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px)
{
    for (uint32_t j = 0; j < h; j++) {
        size_t off = (size_t)(y + j) * C.stride + x;
        fill32(C.back + off, px, w);
        if (C.shadow) copy32(C.fb + off, C.back + off, w);
    }
}

static void draw_glyph(uint32_t col, uint32_t row, unsigned char c, uint32_t fg, uint32_t bg)
{
    if (c > 127) c = '?';
    const uint8_t *g = font8x8[c];
    uint32_t px = C.xoff + col * C.cw, py = C.yoff + row * C.ch;
    for (uint32_t y = 0; y < 8; y++) {
        uint32_t *line = C.back + (size_t)(py + y * C.scale) * C.stride + px;
        for (uint32_t x = 0; x < 8; x++) {
            uint32_t v = ((g[y] >> x) & 1) ? fg : bg;
            for (uint32_t sx = 0; sx < C.scale; sx++) line[x * C.scale + sx] = v;
        }
        for (uint32_t sy = 1; sy < C.scale; sy++)
            copy32(line + (size_t)sy * C.stride, line, C.cw);
        if (C.shadow)
            for (uint32_t sy = 0; sy < C.scale; sy++) {
                size_t off = (size_t)(py + y * C.scale + sy) * C.stride + px;
                copy32(C.fb + off, C.back + off, C.cw);
            }
    }
}

/* ---- cursor (XOR block; always hidden before any other drawing) ---- */
static void cursor_xor(void)
{
    uint32_t px = C.xoff + C.cx * C.cw, py = C.yoff + C.cy * C.ch;
    for (uint32_t y = 0; y < C.ch; y++) {
        size_t off = (size_t)(py + y) * C.stride + px;
        for (uint32_t x = 0; x < C.cw; x++) C.back[off + x] ^= C.cursor_mask;
        if (C.shadow) copy32(C.fb + off, C.back + off, C.cw);
    }
}

static void cursor_hide(void) { if (C.cursor_drawn) { cursor_xor(); C.cursor_drawn = false; } }
static void cursor_show(void) { if (C.blink_on && !C.cursor_drawn) { cursor_xor(); C.cursor_drawn = true; } }

/* ---- scrolling / clearing ---- */
static void scroll_up(void)
{
    uint32_t y0 = C.yoff + C.top * C.ch;
    uint32_t y1 = C.yoff + C.rows * C.ch;
    if (C.rows - C.top > 1) {
        memmove(C.back + (size_t)y0 * C.stride, C.back + (size_t)(y0 + C.ch) * C.stride,
                (size_t)(y1 - y0 - C.ch) * C.stride * 4);
    }
    fill_rect(0, y1 - C.ch, C.w, C.ch, C.bg);   /* also writes the FB for this strip */
    if (C.shadow) flush_lines(y0, y1 - C.ch);
}

static void clear_cells(uint32_t col, uint32_t row, uint32_t n)
{
    while (n) {
        uint32_t take = C.cols - col < n ? C.cols - col : n;
        fill_rect(C.xoff + col * C.cw, C.yoff + row * C.ch, take * C.cw, C.ch, C.bg);
        n -= take;
        col = 0;
        row++;
    }
}

static void newline(void)
{
    C.cx = 0;
    if (C.cy + 1 >= C.rows) scroll_up();
    else C.cy++;
}

/* ---- character output ---- */
static void apply_colors(void)
{
    uint32_t f = C.reverse ? C.bg_rgb : C.fg_rgb, b = C.reverse ? C.fg_rgb : C.bg_rgb;
    C.fg = pack(f);
    C.bg = pack(b);
}

static void put_char(unsigned char c)
{
    switch (c) {
    case '\n': newline(); return;
    case '\r': C.cx = 0; return;
    case '\b': if (C.cx > 0) C.cx--; return;
    case '\t': {
        uint32_t n = 8 - (C.cx % 8);
        while (n--) put_char(' ');
        return;
    }
    case '\a': return;
    default: break;
    }
    if (c < 0x20 || c > 0x7E) c = '?';
    draw_glyph(C.cx, C.cy, c, C.fg, C.bg);
    if (++C.cx >= C.cols) newline();
}

static void sgr(int p)
{
    if (p == 0) { C.fg_rgb = COL_FG; C.bg_rgb = COL_BG; C.bold = false; C.reverse = false; }
    else if (p == 1) C.bold = true;
    else if (p == 22) C.bold = false;
    else if (p == 7) C.reverse = true;
    else if (p == 27) C.reverse = false;
    else if (p >= 30 && p <= 37) C.fg_rgb = vga_pal[ansi_to_vga[p - 30] + (C.bold ? 8 : 0)];
    else if (p == 39) C.fg_rgb = COL_FG;
    else if (p >= 40 && p <= 47) C.bg_rgb = vga_pal[ansi_to_vga[p - 40]];
    else if (p == 49) C.bg_rgb = COL_BG;
    else if (p >= 90 && p <= 97) C.fg_rgb = vga_pal[ansi_to_vga[p - 90] + 8];
    else if (p >= 100 && p <= 107) C.bg_rgb = vga_pal[ansi_to_vga[p - 100] + 8];
}

static void csi_final(char c)
{
    int a = C.np > 0 ? C.params[0] : 0;
    int n = a > 0 ? a : 1;
    switch (c) {
    case 'm':
        if (C.np == 0) sgr(0);
        for (int i = 0; i < C.np; i++) sgr(C.params[i]);
        apply_colors();
        break;
    case 'J':
        if (a == 2) {
            fill_rect(0, C.yoff + C.top * C.ch, C.w, (C.rows - C.top) * C.ch, C.bg);
        } else {
            clear_cells(C.cx, C.cy, (C.rows - C.cy) * C.cols - C.cx);
        }
        break;
    case 'K':
        if (a == 2) clear_cells(0, C.cy, C.cols);
        else clear_cells(C.cx, C.cy, C.cols - C.cx);
        break;
    case 'H':
    case 'f': {
        int r = C.np > 0 && C.params[0] > 0 ? C.params[0] - 1 : 0;
        int cc = C.np > 1 && C.params[1] > 0 ? C.params[1] - 1 : 0;
        C.cy = C.top + (uint32_t)r;
        if (C.cy >= C.rows) C.cy = C.rows - 1;
        C.cx = (uint32_t)cc >= C.cols ? C.cols - 1 : (uint32_t)cc;
        break;
    }
    case 'A': C.cy = (C.cy - C.top > (uint32_t)n) ? C.cy - (uint32_t)n : C.top; break;
    case 'B': C.cy = (C.cy + (uint32_t)n >= C.rows) ? C.rows - 1 : C.cy + (uint32_t)n; break;
    case 'C': C.cx = (C.cx + (uint32_t)n >= C.cols) ? C.cols - 1 : C.cx + (uint32_t)n; break;
    case 'D': C.cx = (C.cx > (uint32_t)n) ? C.cx - (uint32_t)n : 0; break;
    default: break;
    }
}

static void feed(unsigned char c)
{
    if (C.st == ST_NORM) {
        if (c == 0x1B) C.st = ST_ESC; else put_char(c);
    } else if (C.st == ST_ESC) {
        if (c == '[') { C.st = ST_CSI; C.np = 0; C.cur = 0; C.have = false; }
        else C.st = ST_NORM;
    } else {
        if (c >= '0' && c <= '9') {
            if (C.cur < 100000) C.cur = C.cur * 10 + (c - '0');
            C.have = true;
        } else if (c == ';') {
            if (C.np < 4) C.params[C.np++] = C.cur;
            C.cur = 0;
            C.have = false;
        } else {
            if ((C.have || C.np > 0) && C.np < 4) C.params[C.np++] = C.cur;
            csi_final((char)c);
            C.st = ST_NORM;
        }
    }
}

/* ---- public API ---- */
void con_init(const BootInfo *bi)
{
    if (!bi->fb_base || !bi->fb_width || !bi->fb_height || bi->fb_stride < bi->fb_width) return;

    memset(&C, 0, sizeof(C));
    C.fb = (uint32_t *)bi->fb_base;
    C.w = bi->fb_width;
    C.h = bi->fb_height;
    C.stride = bi->fb_stride;
    if (bi->fb_size && (uint64_t)C.stride * C.h * 4 > bi->fb_size)
        C.h = (uint32_t)(bi->fb_size / ((uint64_t)C.stride * 4));

    mask_info(bi->fb_red_mask, &C.sh[0], &C.bits[0]);
    mask_info(bi->fb_green_mask, &C.sh[1], &C.bits[1]);
    mask_info(bi->fb_blue_mask, &C.sh[2], &C.bits[2]);
    C.cursor_mask = bi->fb_red_mask | bi->fb_green_mask | bi->fb_blue_mask;

    C.scale = C.w < 640 ? 1 : C.w < 2200 ? 2 : C.w < 3000 ? 3 : 4;
    C.cw = 8 * C.scale;
    C.ch = 8 * C.scale;
    C.cols = C.w / C.cw;
    C.rows = C.h / C.ch;
    if (C.cols < 20 || C.rows < 4) return;
    C.xoff = (C.w - C.cols * C.cw) / 2;
    C.yoff = (C.h - C.rows * C.ch) / 2;

    size_t bytes = (size_t)C.stride * C.h * 4;
    uint64_t pa = pmm_alloc_contig(ALIGN_UP(bytes, PAGE_SIZE) / PAGE_SIZE);
    if (pa) { C.back = (uint32_t *)pa; C.shadow = true; }
    else C.back = C.fb;

    C.fg_rgb = COL_FG;
    C.bg_rgb = COL_BG;
    apply_colors();
    fill32(C.back, C.bg, (size_t)C.stride * C.h);
    if (C.shadow) flush_lines(0, C.h); else fill32(C.fb, C.bg, (size_t)C.stride * C.h);
    C.blink_on = true;
    C.ready = true;
}

bool con_ready(void) { return C.ready; }

void con_write(const char *s, size_t n)
{
    if (!C.ready) return;
    uint64_t fl = irq_save();
    cursor_hide();
    for (size_t i = 0; i < n; i++) feed((unsigned char)s[i]);
    cursor_show();
    fb_sync();
    irq_restore(fl);
}

void con_set_color(uint32_t fg, uint32_t bg)
{
    if (!C.ready) return;
    uint64_t fl = irq_save();
    C.fg_rgb = fg; C.bg_rgb = bg; C.reverse = false;
    apply_colors();
    irq_restore(fl);
}

void con_get_size(uint32_t *cols, uint32_t *rows)
{
    *cols = C.ready ? C.cols : 80;
    *rows = C.ready ? C.rows : 25;
}

void con_get_pos(uint32_t *col, uint32_t *row)
{
    *col = C.cx;
    *row = C.cy;
}

void con_set_pos(uint32_t col, uint32_t row)
{
    if (!C.ready) return;
    uint64_t fl = irq_save();
    cursor_hide();
    C.cx = col >= C.cols ? C.cols - 1 : col;
    C.cy = row < C.top ? C.top : row >= C.rows ? C.rows - 1 : row;
    cursor_show();
    fb_sync();
    irq_restore(fl);
}

void con_clear(void)
{
    if (!C.ready) return;
    uint64_t fl = irq_save();
    cursor_hide();
    fill_rect(0, C.yoff + C.top * C.ch, C.w, (C.rows - C.top) * C.ch, C.bg);
    C.cx = 0; C.cy = C.top;
    cursor_show();
    fb_sync();
    irq_restore(fl);
}

void con_clear_eos(void)
{
    if (!C.ready) return;
    uint64_t fl = irq_save();
    cursor_hide();
    clear_cells(C.cx, C.cy, (C.rows - C.cy) * C.cols - C.cx);
    cursor_show();
    fb_sync();
    irq_restore(fl);
}

void con_set_top_margin(uint32_t rows)
{
    if (!C.ready || rows + 2 > C.rows) return;
    uint64_t fl = irq_save();
    cursor_hide();
    C.top = rows;
    if (C.cy < C.top) C.cy = C.top;
    cursor_show();
    irq_restore(fl);
}

/* Draw text at a fixed cell without touching the cursor (status bar). */
void con_put_at(uint32_t col, uint32_t row, const char *s, uint32_t fg, uint32_t bg)
{
    if (!C.ready || row >= C.rows) return;
    uint64_t fl = irq_save();
    uint32_t f = pack(fg), b = pack(bg);
    for (; *s && col < C.cols; s++, col++) {
        unsigned char c = (unsigned char)*s;
        draw_glyph(col, row, (c < 0x20 || c > 0x7E) ? '?' : c, f, b);
    }
    fb_sync();
    irq_restore(fl);
}

/* Called from the timer interrupt: blink at 1 Hz (500 ms on / 500 ms off). */
void con_tick(void)
{
    if (!C.ready) return;
    if (++C.blink_cnt < HZ / 2) return;
    C.blink_cnt = 0;
    C.blink_on = !C.blink_on;
    if (C.blink_on) cursor_show(); else cursor_hide();
    fb_sync();
}

void con_info(uint32_t *w, uint32_t *h, uint32_t *scale, uint32_t *cols, uint32_t *rows, bool *shadow)
{
    *w = C.w; *h = C.h; *scale = C.scale; *cols = C.cols; *rows = C.rows; *shadow = C.shadow;
}
