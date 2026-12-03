#include "krill.h"
#define COM1 0x3F8

static int ok;

void serial_init(void) {
    outb(COM1 + 1, 0x00);   /* no interrupts */
    outb(COM1 + 3, 0x80);   /* DLAB */
    outb(COM1 + 0, 0x01);   /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   /* 8N1 */
    outb(COM1 + 2, 0xC7);   /* FIFO */
    outb(COM1 + 4, 0x0B);
    ok = inb(COM1 + 5) != 0xFF;
}

static void raw_putc(u8 c) {
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) ;
    outb(COM1, c);
}

void serial_putc(char c) {
    if (!ok) return;
    if (c == '\n') raw_putc('\r');
    /* erase on terminals: back, blank, back. (This used to call serial_putc('\b')
       from inside itself, which recursed until the stack overflowed.) */
    if (c == '\b') { raw_putc('\b'); raw_putc(' '); }
    raw_putc((u8)c);
}

int serial_tryget(void) {
    if (!ok || !(inb(COM1 + 5) & 1)) return -1;
    int c = inb(COM1);
    if (c == '\r') return '\n';
    if (c == 0x7F) return '\b';
    return c;
}

void serial_puts(const char *s) { while (*s) serial_putc(*s++); }
