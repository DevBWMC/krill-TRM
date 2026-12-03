#include "krill.h"

static const char lower[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
    'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' '
};
static const char upper[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
    'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' '
};

static volatile int buf[64];
static volatile int head, tail;
static int shift, ctrl, caps, ext;
void (*kbd_idle_hook)(void);

static void push(int c) {
    int n = (head + 1) % 64;
    if (n != tail) { buf[head] = c; head = n; }
}

static void on_key(struct regs *r) {
    (void)r;
    u8 sc = inb(0x60);
    if (sc == 0xE0) { ext = 1; return; }
    if (ext) {
        ext = 0;
        switch (sc) {
        case 0x48: push(KEY_UP); break;
        case 0x50: push(KEY_DOWN); break;
        case 0x4B: push(KEY_LEFT); break;
        case 0x4D: push(KEY_RIGHT); break;
        case 0x47: push(KEY_HOME); break;
        case 0x4F: push(KEY_END); break;
        case 0x53: push(KEY_DEL); break;
        case 0x49: push(KEY_PGUP); break;
        case 0x51: push(KEY_PGDN); break;
        case 0x1C: push('\n'); break;          /* keypad enter */
        case 0x35: push('/'); break;           /* keypad slash */
        case 0x1D: ctrl = 1; break;
        case 0x9D: ctrl = 0; break;
        }
        return;
    }
    switch (sc) {
    case 0x2A: case 0x36: shift = 1; return;
    case 0xAA: case 0xB6: shift = 0; return;
    case 0x1D: ctrl = 1; return;
    case 0x9D: ctrl = 0; return;
    case 0x3A: caps = !caps; return;
    }
    if (sc & 0x80) return;
    char c = shift ? upper[sc] : lower[sc];
    if (!c) return;
    if (caps && c >= 'a' && c <= 'z') c -= 32;
    else if (caps && c >= 'A' && c <= 'Z' && shift) c += 32;
    if (ctrl && ((c | 32) >= 'a' && (c | 32) <= 'z')) c = (c | 32) - 'a' + 1;
    push((u8)c);
}

void kbd_init(void) {
    while (inb(0x64) & 1) inb(0x60);   /* flush */
    irq_install(1, on_key);
}

int kbd_caps(void) { return caps; }

static int serial_wait(void) {
    int c = -1;
    for (int i = 0; i < 200000 && c < 0; i++) c = serial_tryget();
    return c;
}

int kbd_trygetc(void) {
    int s = serial_tryget();
    if (s == 27) {   /* ANSI escape sequences from a serial terminal */
        int a = serial_wait();
        if (a != '[' && a != 'O') return KEY_ESC;
        int b = serial_wait();
        switch (b) {
        case 'A': return KEY_UP;    case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT; case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;  case 'F': return KEY_END;
        }
        if (b >= '1' && b <= '6') {
            int t = serial_wait();
            while (t >= 0 && t != '~') t = serial_wait();
            switch (b) {
            case '1': return KEY_HOME; case '4': return KEY_END;
            case '3': return KEY_DEL;  case '5': return KEY_PGUP; case '6': return KEY_PGDN;
            }
        }
        return -1;
    }
    if (s >= 0) return s;
    if (head == tail) return -1;
    int c = buf[tail];
    tail = (tail + 1) % 64;
    return c;
}

int kbd_getc(void) {
    int c;
    while ((c = kbd_trygetc()) < 0) {
        if (kbd_idle_hook) kbd_idle_hook();
        __asm__ volatile("hlt");
    }
    return c;
}
