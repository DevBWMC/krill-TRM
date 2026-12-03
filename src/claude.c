/* claude: Claude in the Krill terminal, through COM2.
 *
 * Krill has no network stack, so a host-side bridge (tools/claude-bridge.py)
 * sits on the other end of the second serial port and calls the Claude API.
 * Claude can answer, and with the user's OK run commands in this shell and
 * write files.
 *
 * Wire protocol (8-bit, COM2 @ 115200). Fields inside a frame split on RS (0x1E).
 *   krill -> host   P EOT                      ping
 *                   N EOT                      new conversation
 *                   Q cwd RS question EOT      ask
 *                   O status RS cwd RS output EOT   result of a tool request
 *                   D EOT                      the user declined a tool request
 *                   L key EOT                  log in with an API key   } the host answers
 *                   U EOT                      use the subscription     } like a question:
 *                   X EOT                      log out                  } text, or NAK text,
 *                   S EOT                      login status             } then EOT
 *                   CAN                        stop the current answer
 *   host  -> krill  ACK                        pong (also sent when the bridge connects)
 *                   text...                    an answer, streamed as it's written
 *                   SOH R command EOT          please run this command line
 *                   SOH W path RS content EOT  please write this file
 *                   SOH T in out context EOT   tokens so far in this answer (no reply)
 *                   NAK message                an error (the rest of the answer)
 *                   EOT                        end of the answer
 */
#include "shell.h"

#define COM2 0x2F8
#define SOH  0x01
#define EOT  0x04
#define ACK  0x06
#define NAK  0x15
#define CAN  0x18
#define RS   0x1E

static int present, busy, auto_ok;
static volatile int online;
static volatile u8 rx[4096];
static volatile u32 rx_head, rx_tail;

static void com2_irq(struct regs *r) {
    (void)r;
    while (inb(COM2 + 5) & 1) {
        u8 c = inb(COM2);
        if (c == ACK) online = 1;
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

int claude_online(void) { return online; }

static void send(char type, const char *a, size_t alen, const char *b, size_t blen);

/* token usage, like Claude Code shows it: this answer, and this conversation */
static u32 tok_in, tok_out, tok_ctx, tok_seen, conv_tokens;
static u32 conv_before;   /* conversation total before this answer */

u32 claude_tokens(void) { return conv_tokens; }

/* 950 -> "950", 12345 -> "12.3k", 2400000 -> "2.4M" */
static const char *kfmt(u32 n, char *buf) {
    if (n < 1000) ksnprintf(buf, 12, "%u", n);
    else if (n < 1000000) ksnprintf(buf, 12, "%u.%uk", n / 1000, (n % 1000) / 100);
    else ksnprintf(buf, 12, "%u.%uM", n / 1000000, (n % 1000000) / 100000);
    return buf;
}

static void parse_usage(const char *p) {
    u32 v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') v[i] = v[i] * 10 + (u32)(*p++ - '0');
    }
    tok_in = v[0]; tok_out = v[1]; tok_ctx = v[2]; tok_seen = 1;
    conv_tokens = conv_before + tok_in + tok_out;
}

static void new_conversation(void) {
    send('N', 0, 0, 0, 0);
    auto_ok = 0;
    conv_tokens = 0;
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

static void tx_data(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] != EOT && s[i] != CAN) tx((u8)s[i]);
}

static void send(char type, const char *a, size_t alen, const char *b, size_t blen) {
    tx((u8)type);
    tx_data(a, alen);
    tx_data(b, blen);
    tx(EOT);
}

static int bridge_up(void) {
    if (!present) return online = 0;
    rx_tail = rx_head;
    tx('P'); tx(EOT);
    for (int c; (c = rx_wait(400)) >= 0; ) if (c == ACK) return online = 1;
    return online = 0;
}

static void no_bridge(void) {
    sh_err("claude: no bridge on COM2\n");
    sh_printf("  start Krill with the bridge on the host:  make run\n");
}

/* ================= word-wrapping printer ================= */

static int col, wrapped;
static char word[80];
static int wlen;

static void flush_word(void) {
    if (!wlen) return;
    if (col && col + wlen > 79) { sh_putc('\n'); col = 0; wrapped = 1; }
    sh_write(word, wlen);
    col += wlen;
    wlen = 0;
    wrapped = 0;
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

static void end_line(void) {
    flush_word();
    if (col) { sh_putc('\n'); col = 0; }
}

/* ================= tools ================= */

/* ask before Claude acts; 1 yes, 0 no, -1 Ctrl+C.
   Keys typed before the question appeared can't answer it: they're set aside and
   handed back afterwards, along with any other keys pressed while it waits. */
static int typed[128], ntyped;

static void keep_key(int c) { if (ntyped < 128) typed[ntyped++] = c; }

static int ask_key(void);

static int confirm(void) {
    if (auto_ok) return 1;
    ntyped = kbd_stash(typed, 128);
    int r = ask_key();
    kbd_restore(typed, ntyped);
    return r;
}

static int ask_key(void) {
    cprintf(DGRAY, "    allow? ");
    cprintf(YELLOW, "y"); cprintf(DGRAY, "es / ");
    cprintf(YELLOW, "n"); cprintf(DGRAY, "o / ");
    cprintf(YELLOW, "a"); cprintf(DGRAY, "lways (this chat) ");
    for (;;) {
        int c = kbd_getc();
        if (c == 'y' || c == 'Y' || c == '\n') { cprintf(LGREEN, "yes\n"); return 1; }
        if (c == 'a' || c == 'A') { cprintf(LGREEN, "always\n"); auto_ok = 1; return 1; }
        if (c == 'n' || c == 'N' || c == KEY_ESC) { cprintf(LRED, "no\n"); return 0; }
        if (c == 3) { cprintf(DGRAY, "^C\n"); return -1; }
        keep_key(c);
    }
}

static void show_output(const char *s, size_t n) {
    int lines = 0, shown = 0;
    for (size_t i = 0; i < n; i++) if (s[i] == '\n' || i == n - 1) lines++;
    for (size_t i = 0; i < n && shown < 6; shown++) {
        size_t e = i;
        while (e < n && s[e] != '\n') e++;
        char buf[80];
        size_t l = e - i > 74 ? 74 : e - i;
        memcpy(buf, s + i, l); buf[l] = 0;
        cprintf(DGRAY, "    %s\n", buf);
        i = e + 1;
    }
    if (lines > shown) cprintf(DGRAY, "    ... %d more lines\n", lines - shown);
}

/* Ctrl+C sends CAN first, so the bridge stops before it reads the refusal */
static void decline(int ok) {
    if (ok < 0) tx(CAN);
    send('D', 0, 0, 0, 0);
}

static const char *const interactive[] = { "claude", "edit", "swim", "watch", "yes", NULL };

static void reply(int status, const char *out, size_t n) {
    char head[FS_PATH + 24];
    int hl = ksnprintf(head, sizeof head, "%d%c%s%c", status, RS, sh_cwd, RS);
    if (n > 8000) n = 8000;
    send('O', head, hl, out, n);
}

/* returns -1 if the user pressed Ctrl+C */
static int tool_run(char *cmd) {
    while (*cmd == ' ') cmd++;
    cprintf(LCYAN, "  \x10 run ");
    cprintf(WHITE, "%s\n", cmd);
    char first[24]; int i = 0;
    while (cmd[i] && cmd[i] != ' ' && i < 23) { first[i] = cmd[i]; i++; }
    first[i] = 0;
    for (int k = 0; interactive[k]; k++)
        if (!strcmp(first, interactive[k])) {
            static const char msg[] = "not run: that command is interactive and can't run from claude";
            cprintf(DGRAY, "    (interactive - skipped)\n");
            reply(1, msg, sizeof msg - 1);
            return 0;
        }
    int ok = confirm();
    if (ok <= 0) { decline(ok); return ok; }
    size_t len; int rc;
    char *out = sh_capture(cmd, &len, &rc);
    show_output(out, len);
    if (rc) cprintf(LRED, "    exit %d\n", rc);
    reply(rc, out, len);
    kfree(out);
    return 0;
}

static int tool_write(char *body, size_t n) {
    size_t s = 0;
    while (s < n && body[s] != RS) s++;
    if (s == n) { reply(1, "bad request", 11); return 0; }
    body[s] = 0;
    const char *content = body + s + 1;
    size_t clen = n - s - 1;
    cprintf(LCYAN, "  \x10 write ");
    cprintf(WHITE, "%s", body);
    cprintf(DGRAY, " (%u bytes)\n", clen);
    show_output(content, clen);
    int ok = confirm();
    if (ok <= 0) { decline(ok); return ok; }
    char p[FS_PATH], msg[FS_PATH + 48];
    int e = sh_resolve(body, p);
    if (!e) e = fs_write(p, content, clen, 0);
    int ml = e ? ksnprintf(msg, sizeof msg, "error: %s", fs_strerror(e))
               : ksnprintf(msg, sizeof msg, "wrote %u bytes to %s", clen, p);
    if (e) cprintf(LRED, "    %s\n", msg);
    reply(e ? 1 : 0, msg, ml);
    return 0;
}

/* read a host frame after SOH and carry it out; -1 if the user cancelled,
   1 if it was only information (token counts) */
static int tool_request(void) {
    size_t cap = 1024, n = 0;
    char *b = kmalloc(cap);
    for (;;) {
        int c = rx_wait(5000);
        if (c < 0 || c == EOT) break;
        if (n + 2 > cap) {
            if (cap >= 65536) continue;      /* too big: drop the rest */
            cap *= 2; b = krealloc(b, cap);
        }
        b[n++] = (char)c;
    }
    b[n] = 0;
    int rc = 0;
    if (n && b[0] == 'T') { parse_usage(b + 1); rc = 1; }      /* info only */
    else {
        end_line();
        if (n && b[0] == 'R') rc = tool_run(b + 1);
        else if (n && b[0] == 'W') rc = tool_write(b + 1, n - 1);
        else send('D', 0, 0, 0, 0);
    }
    kfree(b);
    return rc;
}

/* ================= answers ================= */

static const char spin[] = "|/-\\";

/* read one answer until EOT; returns 0 ok, 1 error, 130 interrupted, -1 lost bridge */
static int spin_len;

/* "| 12s  v 1.2k" after the cursor, without moving it */
static void spin_draw(int frame, u32 started) {
    int x, y;
    vga_get_pos(&x, &y);
    char s[40], k[12];
    u32 secs = (timer_ticks() - started) / HZ;
    int n = tok_seen ? ksnprintf(s, sizeof s, "%c %us  \x19 %s", spin[frame % 4], secs, kfmt(tok_out, k))
                     : ksnprintf(s, sizeof s, "%c %us", spin[frame % 4], secs);
    for (int i = 0; i < n && x + i < 80; i++)
        vga_putat(x + i, y, s[i], ATTR(i ? DGRAY : LCYAN, sh_theme->bg));
    spin_len = n;
}

static void spin_clear(void) {
    int x, y;
    vga_get_pos(&x, &y);
    for (int i = 0; i < spin_len && x + i < 80; i++) vga_putat(x + i, y, ' ', ATTR(sh_theme->fg, sh_theme->bg));
    spin_len = 0;
}

/* dim summary under an answer: tokens in/out, context size, time */
static void usage_line(u32 started) {
    if (!tok_seen || !sh_tty()) return;
    char a[12], b[12], c[12], t[12];
    u32 tenths = (timer_ticks() - started) * 10 / HZ;
    ksnprintf(t, sizeof t, "%u.%us", tenths / 10, tenths % 10);
    cprintf(DGRAY, "  \x18 %s in  \x19 %s out  \xB3 context %s  \xB3 %s\n",
            kfmt(tok_in, a), kfmt(tok_out, b), kfmt(tok_ctx, c), t);
}

static int read_answer(void) {
    int waiting = 1, err = 0, cancelled = 0, frame = 0;
    u32 last = timer_ticks(), spun = last, started = last;
    col = wlen = wrapped = 0;
    tok_in = tok_out = tok_ctx = tok_seen = 0;
    spin_len = 0;
    conv_before = conv_tokens;
    for (;;) {
        /* only Ctrl+C means something here; anything else typed ahead stays
           queued for the next prompt instead of being thrown away */
        if (kbd_take_ctrl_c() && !cancelled) { tx(CAN); cancelled = 1; last = timer_ticks(); }
        int c = rx_get();
        if (c < 0) {
            /* thinking can take a while, but a cancel should end quickly */
            if (cancelled && timer_ticks() - last > 5 * HZ) break;
            if (timer_ticks() - last > 600 * HZ) return -1;
            if (waiting && sh_tty() && timer_ticks() - spun >= HZ / 8) {
                spun = timer_ticks();
                spin_draw(++frame, started);
            }
            __asm__ volatile("hlt");
            continue;
        }
        last = timer_ticks();
        int was_waiting = waiting;
        if (waiting && sh_tty()) spin_clear();
        waiting = 0;
        if (c == EOT) break;
        if (c == ACK) continue;
        if (c == SOH) {
            int r = tool_request();
            if (r < 0) cancelled = 2;   /* the prompt already showed ^C */
            last = timer_ticks();
            waiting = r == 1 ? was_waiting : 1;   /* after a tool, Claude thinks again */
            continue;
        }
        if (c == NAK) {
            err = 1; end_line();
            sh_cprintf(LRED, "error: "); col = 7;   /* so wrapping counts the prefix */
            vga_setcolor(LRED, sh_theme->bg);
            continue;
        }
        out_char((char)c);
    }
    if (spin_len) spin_clear();
    end_line();
    if (err) vga_setcolor(sh_theme->fg, sh_theme->bg);
    if (cancelled) { if (cancelled == 1) cprintf(DGRAY, "^C\n"); return 130; }
    usage_line(started);
    return err;
}

/* simple line editor for chat mode; mask hides what's typed (for keys).
   returns -1 on Ctrl+C / Ctrl+D */
static int chat_line(char *buf, int max, char mask) {
    int n = 0;
    for (;;) {
        int c = kbd_getc();
        if (c == '\n') { buf[n] = 0; kprintf("\n"); return n; }
        if (c == 3 || (c == CTRL('d') && !n)) { kprintf("\n"); return -1; }
        if (c == '\b') { if (n) { n--; kprintf("\b"); } continue; }
        if (c == CTRL('u')) { while (n) { n--; kprintf("\b"); } continue; }
        if (c >= 32 && c < 127 && n < max - 1) { buf[n++] = (char)c; vga_putc(mask ? mask : (char)c); }
    }
}

static int ask(const char *q, size_t qlen, const char *extra, size_t elen) {
    tx('Q');
    tx_data(sh_cwd, strlen(sh_cwd));
    tx(RS);
    tx_data(q, qlen);
    tx_data(extra, elen);
    tx(EOT);
    int rc = read_answer();
    if (rc < 0) { sh_err("claude: lost the bridge\n"); online = 0; return 1; }
    return rc;
}

static int chat(void) {
    sh_cprintf(LCYAN, "claude");
    sh_printf(" - Claude is in your terminal, and can run commands when you allow it.\n");
    sh_cprintf(DGRAY, "/new resets the conversation, /exit or Ctrl+C leaves\n");
    static char line[LINE];
    for (;;) {
        sh_cprintf(YELLOW, "\nyou> ");
        vga_setcolor(WHITE, sh_theme->bg);
        int n = chat_line(line, sizeof line, 0);
        vga_setcolor(sh_theme->fg, sh_theme->bg);
        if (n < 0 || !strcmp(line, "/exit") || !strcmp(line, "/quit")) return 0;
        if (!n) continue;
        if (!strcmp(line, "/new")) { new_conversation(); sh_cprintf(DGRAY, "(new conversation)\n"); continue; }
        sh_cprintf(LCYAN, "claude> ");
        if (ask(line, n, 0, 0) == 1 && !bridge_up()) return 1;
    }
}

/* ================= account ================= */

static int bridge_say(char type, const char *a, size_t alen) {
    send(type, a, alen, 0, 0);
    int rc = read_answer();
    if (rc < 0) { sh_err("claude: lost the bridge\n"); online = 0; return 1; }
    return rc;
}

/* claude login [api-key] | claude logout | claude status
   The key goes to the bridge, which checks it with the API and keeps it on
   the host (~/.config/krill-os/api-key, readable only by you). */
static int account(int argc, char **argv) {
    if (!strcmp(argv[1], "status")) return bridge_say('S', 0, 0);
    if (!strcmp(argv[1], "logout")) return bridge_say('X', 0, 0);

    if (argc > 3) { sh_err("usage: claude login [api-key | subscription]\n"); return 2; }
    if (argc == 3 && !strcmp(argv[2], "subscription")) return bridge_say('U', 0, 0);
    if (argc == 3) return bridge_say('L', argv[2], strlen(argv[2]));

    static char key[200];
    sh_printf("Paste an API key from platform.claude.com/settings/keys (it stays hidden),\n");
    sh_printf("or press Enter to use your Claude subscription (through Claude Code on the host).\n");
    sh_cprintf(YELLOW, "key> ");
    int n = chat_line(key, sizeof key, '*');
    if (n < 0) return 130;
    int rc = n ? bridge_say('L', key, n) : bridge_say('U', 0, 0);
    memset(key, 0, sizeof key);
    return rc;
}

static int claude_main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && (!strcmp(argv[1], "login") || ((!strcmp(argv[1], "logout") || !strcmp(argv[1], "status")) && argc == 2))) {
        if (!bridge_up()) { no_bridge(); return 1; }
        return account(argc, argv);
    }
    if (argc > 1 && (!strcmp(argv[1], "-n") || !strcmp(argv[1], "--new"))) first = 2;
    if (!bridge_up()) { no_bridge(); return 1; }
    if (first == 2) new_conversation();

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

int c_claude(int argc, char **argv) {
    if (busy) { sh_err("claude: already running\n"); return 1; }
    busy = 1;
    int rc = claude_main(argc, argv);
    busy = 0;
    return rc;
}

/* "? question" at the prompt */
int claude_quick(const char *q) {
    while (*q == ' ') q++;
    char *argv[3] = { "claude", (char *)q, NULL };
    return c_claude(*q ? 2 : 1, argv);
}
