#include "krill.h"

static volatile u32 ticks;
static u32 freq = 100;

static void on_tick(struct regs *r) { (void)r; ticks++; }

void timer_init(u32 hz) {
    freq = hz;
    u32 div = 1193182 / hz;
    outb(0x43, 0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
    irq_install(0, on_tick);
}

u32 timer_ticks(void) { return ticks; }

void sleep_ms(u32 ms) {
    u32 end = ticks + (ms * freq + 999) / 1000;
    while (ticks < end) __asm__ volatile("hlt");
}

static u8 cmos(u8 reg) { outb(0x70, reg); return inb(0x71); }

void rtc_read(int *y, int *mo, int *d, int *h, int *mi, int *s) {
    while (cmos(0x0A) & 0x80) ;
    u8 sec = cmos(0x00), min = cmos(0x02), hr = cmos(0x04), day = cmos(0x07), mon = cmos(0x08), yr = cmos(0x09);
    u8 b = cmos(0x0B);
    int pm = hr & 0x80; hr &= 0x7F;
    if (!(b & 0x04)) {
#define BCD(x) (((x) & 0x0F) + ((x) >> 4) * 10)
        sec = BCD(sec); min = BCD(min); hr = BCD(hr); day = BCD(day); mon = BCD(mon); yr = BCD(yr);
    }
    if (!(b & 0x02) && pm) hr = (hr + 12) % 24;
    *y = 2000 + yr; *mo = mon; *d = day; *h = hr; *mi = min; *s = sec;
}
