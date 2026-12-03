#include "krill.h"

/* VGA text console with a scrolling region (rows top..24), scrollback, and serial mirror */

static volatile u16 *const VGA = (u16 *)0xB8000;
static int cx, cy, top;
static u8 color = ATTR(LGRAY, BLACK);
static int mute;

#define SB_LINES 500
static u16 sb[SB_LINES][VGA_W];
static int sb_head, sb_count;           /* sb_head = next slot to write */
static int view_off;
static u16 live[VGA_H * VGA_W];

static void move_cursor(void) {
    u16 pos = cy * VGA_W + cx;
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}

void vga_cursor_show(int on) {
    outb(0x3D4, 0x0A);
    if (on) { outb(0x3D5, (inb(0x3D5) & 0xC0) | 13); outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15); }
    else outb(0x3D5, 0x20);
}

void vga_setcolor(u8 fg, u8 bg) { color = ATTR(fg & 15, bg & 15); }
u8   vga_getcolor(void) { return color; }
void vga_mute_serial(int m) { mute = m; }
int  vga_get_top(void) { return top; }

void vga_set_top(int t) {
    top = t;
    if (cy < top) { cy = top; cx = 0; move_cursor(); }
}

int vga_viewing(void) { return view_off; }

static void restore_live(void) {
    if (!view_off) return;
    for (int i = top * VGA_W; i < VGA_W * VGA_H; i++) VGA[i] = live[i];
    view_off = 0;
    vga_cursor_show(1);
    move_cursor();
}

void vga_view_reset(void) { restore_live(); }

void vga_view_scroll(int delta) {
    int noff = view_off + delta;
    if (noff < 0) noff = 0;
    if (noff > sb_count) noff = sb_count;
    if (noff == view_off) return;
    if (!noff) { restore_live(); return; }
    if (!view_off) for (int i = top * VGA_W; i < VGA_W * VGA_H; i++) live[i] = VGA[i];
    view_off = noff;
    int rows = VGA_H - top, start = sb_count - noff;
    for (int r = 0; r < rows; r++) {
        int idx = start + r;
        volatile u16 *dst = VGA + (top + r) * VGA_W;
        if (idx < sb_count) {
            u16 *src = sb[(sb_head - sb_count + idx + SB_LINES) % SB_LINES];
            for (int x = 0; x < VGA_W; x++) dst[x] = src[x];
        } else {
            u16 *src = live + (top + idx - sb_count) * VGA_W;
            for (int x = 0; x < VGA_W; x++) dst[x] = src[x];
        }
    }
    char tag[40];
    ksnprintf(tag, sizeof tag, " scrollback -%d/%d  PgUp PgDn ", noff, sb_count);
    vga_strat(VGA_W - strlen(tag), top, tag, ATTR(BLACK, YELLOW));
    vga_cursor_show(0);
}

void vga_clear(void) {
    restore_live();
    for (int i = top * VGA_W; i < VGA_W * VGA_H; i++) VGA[i] = (u16)' ' | (color << 8);
    cx = 0; cy = top;
    move_cursor();
}

void vga_fill(u8 attr) {
    restore_live();
    for (int i = 0; i < VGA_W * VGA_H; i++) VGA[i] = (u16)' ' | (attr << 8);
    cx = 0; cy = top;
    move_cursor();
}

void vga_init(void) {
    /* turn the blink bit into a bright-background bit: 16 background colors */
    inb(0x3DA);
    outb(0x3C0, 0x30);
    u8 mode = inb(0x3C1);
    outb(0x3C0, mode & ~0x08);
    outb(0x3C0, 0x20);
    vga_fill(color);
    vga_cursor_show(1);
}

void vga_putat(int x, int y, char c, u8 attr) {
    if (x >= 0 && x < VGA_W && y >= 0 && y < VGA_H) VGA[y * VGA_W + x] = (u8)c | (attr << 8);
}

void vga_strat(int x, int y, const char *s, u8 attr) { while (*s) vga_putat(x++, y, *s++, attr); }

void vga_get_pos(int *x, int *y) { *x = cx; *y = cy; }
void vga_set_pos(int x, int y) { cx = x; cy = y; move_cursor(); }

static void scroll(void) {
    if (cy < VGA_H) return;
    u16 *line = sb[sb_head];
    for (int x = 0; x < VGA_W; x++) line[x] = VGA[top * VGA_W + x];
    sb_head = (sb_head + 1) % SB_LINES;
    if (sb_count < SB_LINES) sb_count++;
    for (int i = top * VGA_W; i < (VGA_H - 1) * VGA_W; i++) VGA[i] = VGA[i + VGA_W];
    for (int x = 0; x < VGA_W; x++) VGA[(VGA_H - 1) * VGA_W + x] = (u16)' ' | (color << 8);
    cy = VGA_H - 1;
}

void vga_putc(char c) {
    restore_live();
    if (!mute) serial_putc(c);
    if (c == '\n') { cx = 0; cy++; }
    else if (c == '\r') cx = 0;
    else if (c == '\b') {
        if (cx > 0) cx--;
        else if (cy > top) { cy--; cx = VGA_W - 1; }
        VGA[cy * VGA_W + cx] = (u16)' ' | (color << 8);
    }
    else if (c == '\t') { int n = 4 - (cx & 3); while (n--) vga_putc(' '); return; }
    else { VGA[cy * VGA_W + cx] = (u8)c | (color << 8); cx++; }
    if (cx >= VGA_W) { cx = 0; cy++; }
    scroll();
    move_cursor();
}

void vga_puts(const char *s) { while (*s) vga_putc(*s++); }

void kprintf(const char *fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt);
    kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    vga_puts(buf);
}

void cprintf(u8 fg, const char *fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt);
    kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    u8 old = color;
    color = (old & 0xF0) | (fg & 15);
    vga_puts(buf);
    color = old;
}
