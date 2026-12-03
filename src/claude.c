/* claude: talk to Claude through COM2.
 *
 * Krill has no network stack, so a host-side bridge (tools/claude-bridge.py)
 * sits on the other end of the second serial port and calls the Claude API.
 *
 * Wire protocol (8-bit, COM2 @ 115200):
 *   krill -> host   <type><payload>EOT     type: P ping, Q question, N new chat
 *                   CAN                    stop the current answer
 *   host  -> krill  ACK                    reply to a ping
 *                   <text...>EOT           an answer, streamed as it's written
 *                   NAK<message>EOT        an error
 */
#include "shell.h"

#define COM2 0x2F8
#define EOT  0x04
#define ACK  0x06
#define NAK  0x15
#define CAN  0x18

static int present;
static volatile u8 rx[4096];
static volatile u32 rx_head, rx_tail;

static void com2_irq(struct regs *r) {
    (void)r;
    while (inb(COM2 + 5) & 1) {
        u8 c = inb(COM2);
        u32 n = (rx_head + 1) % sizeof rx;
        if (n != rx_tail) { rx[rx_head] = c; rx_head = n; }
    }
}

void claude_init(void) {
    outb(COM2 + 1, 0x00);
    outb(COM2 + 3, 0x80);
    outb(COM2 + 0, 0x01);   /* 115200 baud */
    outb(COM2 + 1, 0x00);
    outb(COM2 + 3, 0x03);   /* 8N1 */
    outb(COM2 + 2, 0xC7);   /* FIFO */
    outb(COM2 + 4, 0x0B);   /* DTR, RTS, OUT2 (IRQ enable) */
    present = inb(COM2 + 5) != 0xFF;
    if (!present) return;
    irq_install(3, com2_irq);
    outb(COM2 + 1, 0x01);   /* interrupt on received data */
}

static void tx(u8 c) {
    for (int i = 0; i < 1000000 && !(inb(COM2 + 5) & 0x20); i++) ;
    outb(COM2, c);
}

static int rx_get(void) {
    if (rx_head == rx_tail) return -1;
    int c = rx[rx_tail];
    rx_tail = (rx_tail + 1) % sizeof rx;
    return c;
}

/* wait up to ms for a byte; -1 on timeout */
static int rx_wait(u32 ms) {
    u32 end = timer_ticks() + (ms * HZ + 999) / 1000;
    for (;;) {
        int c = rx_get();
        if (c >= 0 || timer_ticks() >= end) return c;
        __asm__ volatile("hlt");
    }
}

static void send(char type, const char *a, size_t alen, const char *b, size_t blen) {
    tx((u8)type);
    for (size_t i = 0; i < alen; i++) if (a[i] != EOT && a[i] != CAN) tx((u8)a[i]);
    for (size_t i = 0; i < blen; i++) if (b[i] != EOT && b[i] != CAN) tx((u8)b[i]);
    tx(EOT);
}

static int bridge_up(void) {
    if (!present) return 0;
    rx_tail = rx_head;
    tx('P'); tx(EOT);
    for (int c; (c = rx_wait(400)) >= 0; ) if (c == ACK) return 1;
    return 0;
}

static void no_bridge(void) {
    sh_err("claude: no bridge on COM2\n");
    sh_printf("  start Krill with the bridge on the host:  make run-claude\n");
}

/* word-wrapping printer for the screen */
static int col, wrapped;
static char word[80];
static int wlen;

static void flush_word(void) {
    if (!wlen) return;
    if (col && col + wlen > 79) { sh_putc('\n'); col = 0; wrapped = 1; }
    sh_write(word, wlen);
    wrapped = 0;
    col += wlen;
    wlen = 0;
}

static void out_char(char c) {
    if (!sh_tty()) { sh_putc(c); return; }
    if (c == '\n') { flush_word(); sh_putc('\n'); col = wrapped = 0; return; }
    if (c == '\t') c = ' ';
    if ((u8)c < 32) return;
    if (c == ' ') {
        flush_word();
        if (!wrapped && col < 79) { sh_putc(' '); col++; }   /* keeps indentation */
        return;
    }
    word[wlen++] = c;
    if (wlen == 79) flush_word();
}

static const char spin[] = "|/-\\";

/* read one answer until EOT; returns 0 ok, 1 error, 130 interrupted, -1 lost bridge */
static int read_answer(void) {
    int x, y, first = 1, err = 0, cancelled = 0, frame = 0;
    u32 last = timer_ticks(), spun = last;
    col = wlen = wrapped = 0;
    vga_get_pos(&x, &y);
    if (sh_tty()) vga_putat(x, y, spin[0], ATTR(DGRAY, sh_theme->bg));
    for (;;) {
        int k = kbd_trygetc();
        if (k == 3 && !cancelled) { tx(CAN); cancelled = 1; last = timer_ticks(); }
        int c = rx_get();
        if (c < 0) {
            /* thinking can take a while, but a cancel should end quickly */
            if (cancelled && timer_ticks() - last > 5 * HZ) return 130;
            if (timer_ticks() - last > 600 * HZ) return -1;
            if (first && sh_tty() && timer_ticks() - spun >= HZ / 8) {
                spun = timer_ticks();
                vga_get_pos(&x, &y);
                vga_putat(x, y, spin[++frame % 4], ATTR(DGRAY, sh_theme->bg));
            }
            __asm__ volatile("hlt");
            continue;
        }
        last = timer_ticks();
        if (first && sh_tty()) { vga_get_pos(&x, &y); vga_putat(x, y, ' ', ATTR(sh_theme->fg, sh_theme->bg)); }
        first = 0;
        if (c == EOT) break;
        if (c == ACK) continue;
        if (c == NAK) { err = 1; flush_word(); sh_cprintf(LRED, "error: "); vga_setcolor(LRED, sh_theme->bg); continue; }
        out_char((char)c);
    }
    flush_word();
    if (col) sh_putc('\n');
    if (err) vga_setcolor(sh_theme->fg, sh_theme->bg);
    if (cancelled) { cprintf(DGRAY, "^C\n"); return 130; }
    return err;
}

/* simple line editor for chat mode; returns -1 on Ctrl+C / Ctrl+D */
static int chat_line(char *buf, int max) {
    int n = 0;
    for (;;) {
        int c = kbd_getc();
        if (c == '\n') { buf[n] = 0; kprintf("\n"); return n; }
        if (c == 3 || (c == CTRL('d') && !n)) { kprintf("\n"); return -1; }
        if (c == '\b') { if (n) { n--; kprintf("\b"); } continue; }
        if (c == CTRL('u')) { while (n) { n--; kprintf("\b"); } continue; }
        if (c >= 32 && c < 127 && n < max - 1) { buf[n++] = (char)c; vga_putc((char)c); }
    }
}

static int ask(const char *q, size_t qlen, const char *extra, size_t elen) {
    send('Q', q, qlen, extra, elen);
    int rc = read_answer();
    if (rc < 0) { sh_err("claude: lost the bridge\n"); return 1; }
    return rc;
}

static int chat(void) {
    sh_cprintf(LCYAN, "claude");
    sh_printf(" - chatting with Claude over COM2. ");
    sh_cprintf(DGRAY, "/new resets, /exit or Ctrl+C leaves\n");
    static char line[LINE];
    for (;;) {
        sh_cprintf(YELLOW, "\nyou> ");
        vga_setcolor(WHITE, sh_theme->bg);
        int n = chat_line(line, sizeof line);
        vga_setcolor(sh_theme->fg, sh_theme->bg);
        if (n < 0 || !strcmp(line, "/exit") || !strcmp(line, "/quit")) return 0;
        if (!n) continue;
        if (!strcmp(line, "/new")) { send('N', 0, 0, 0, 0); sh_cprintf(DGRAY, "(new conversation)\n"); continue; }
        sh_cprintf(LCYAN, "claude> ");
        if (ask(line, n, 0, 0) == 1 && !bridge_up()) return 1;
    }
}

int c_claude(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && (!strcmp(argv[1], "-n") || !strcmp(argv[1], "--new"))) first = 2;
    if (!bridge_up()) { no_bridge(); return 1; }
    if (first == 2) send('N', 0, 0, 0, 0);

    if (argc <= first && !sh_in) {
        if (first == 2 && argc == 2 && !sh_tty()) return 0;
        return chat();
    }

    /* one-shot: words are the question, piped text is attached below it */
    size_t n = 1;
    for (int i = first; i < argc; i++) n += strlen(argv[i]) + 1;
    char *q = kmalloc(n), *p = q;
    for (int i = first; i < argc; i++) {
        size_t l = strlen(argv[i]);
        memcpy(p, argv[i], l); p += l;
        if (i < argc - 1) *p++ = ' ';
    }
    *p = 0;
    size_t qlen = p - q;
    int rc;
    if (sh_in && !qlen) rc = ask(sh_in, sh_inlen, 0, 0);
    else if (sh_in) {
        static const char sep[] = "\n\n--- piped input ---\n";
        char *full = kmalloc(qlen + sizeof sep + 1);
        memcpy(full, q, qlen);
        memcpy(full + qlen, sep, sizeof sep - 1);
        rc = ask(full, qlen + sizeof sep - 1, sh_in, sh_inlen);
        kfree(full);
    } else rc = ask(q, qlen, 0, 0);
    kfree(q);
    return rc;
}
