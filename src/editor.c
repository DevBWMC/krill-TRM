#include "shell.h"

/* kedit: a small full-screen editor (nano-style keys) */

#define ML   1024
#define MW   160
#define TOPR 1
#define ROWS (VGA_H - 3)
#define GUT  5
#define COLS (VGA_W - GUT)

static char (*L)[MW];
static int nl, cx, cy, rowoff, coloff, dirty, quit_warn;
static char path[FS_PATH], msg[80], clip[MW];
static int has_clip;

#define C_TEXT  ATTR(LGRAY, BLACK)
#define C_CUR   ATTR(WHITE, BLACK)
#define C_GUT   ATTR(DGRAY, BLACK)
#define C_TILDE ATTR(BLUE, BLACK)
#define C_BAR   ATTR(BLACK, LCYAN)
#define C_HELP  ATTR(BLACK, LGRAY)
#define C_KEY   ATTR(WHITE, DGRAY)
#define C_MSG   ATTR(YELLOW, BLACK)

static int llen(int i) { return strlen(L[i]); }

static void load(void) {
    nl = 0;
    size_t len;
    const char *d = fs_read(path, &len);
    if (d) {
        size_t i = 0;
        while (i < len && nl < ML) {
            int c = 0;
            while (i < len && d[i] != '\n') {
                char ch = d[i++];
                if (ch == '\t') { for (int k = 0; k < 4 && c < MW - 1; k++) L[nl][c++] = ' '; }
                else if (c < MW - 1) L[nl][c++] = ch;
            }
            L[nl++][c] = 0;
            i++;
        }
    }
    if (!nl) { L[0][0] = 0; nl = 1; }
    ksnprintf(msg, sizeof msg, d ? "opened %s (%d lines)" : "new file %s", path, nl);
}

static int save(void) {
    size_t total = 0;
    for (int i = 0; i < nl; i++) total += llen(i) + 1;
    char *b = kmalloc(total + 1), *p = b;
    for (int i = 0; i < nl; i++) { int l = llen(i); memcpy(p, L[i], l); p += l; *p++ = '\n'; }
    int e = fs_write(path, b, total, 0);
    kfree(b);
    if (e) { ksnprintf(msg, sizeof msg, "save failed: %s", fs_strerror(e)); return 1; }
    dirty = 0;
    ksnprintf(msg, sizeof msg, "wrote %d lines, %u bytes", nl, total);
    return 0;
}

static void draw(void) {
    if (cy < rowoff) rowoff = cy;
    if (cy >= rowoff + ROWS) rowoff = cy - ROWS + 1;
    if (cx < coloff) coloff = cx;
    if (cx >= coloff + COLS) coloff = cx - COLS + 1;

    char s[96];
    for (int x = 0; x < VGA_W; x++) vga_putat(x, 0, ' ', C_BAR);
    ksnprintf(s, sizeof s, " kedit \xB3 %s%s", path, dirty ? " [modified]" : "");
    vga_strat(0, 0, s, C_BAR);
    ksnprintf(s, sizeof s, "Ln %d/%d  Col %d ", cy + 1, nl, cx + 1);
    vga_strat(VGA_W - strlen(s), 0, s, C_BAR);

    for (int r = 0; r < ROWS; r++) {
        int i = rowoff + r, y = TOPR + r;
        if (i < nl) {
            ksnprintf(s, sizeof s, "%4d ", i + 1);
            vga_strat(0, y, s, i == cy ? ATTR(YELLOW, BLACK) : C_GUT);
            int l = llen(i);
            for (int c = 0; c < COLS; c++) {
                int k = coloff + c;
                vga_putat(GUT + c, y, k < l ? L[i][k] : ' ', i == cy ? C_CUR : C_TEXT);
            }
        } else {
            vga_strat(0, y, "   ~ ", C_TILDE);
            for (int c = GUT; c < VGA_W; c++) vga_putat(c, y, ' ', C_TEXT);
        }
    }
    for (int x = 0; x < VGA_W; x++) vga_putat(x, VGA_H - 2, ' ', C_MSG);
    vga_strat(1, VGA_H - 2, msg, C_MSG);

    static const char *help[][2] = { {"^S","Save"}, {"^Q","Quit"}, {"^F","Find"}, {"^G","Go to"},
                                     {"^K","Cut line"}, {"^U","Paste"}, {"^D","Dup line"} };
    int x = 0;
    for (int i = 0; i < VGA_W; i++) vga_putat(i, VGA_H - 1, ' ', C_HELP);
    for (unsigned i = 0; i < sizeof help / sizeof help[0]; i++) {
        vga_strat(x, VGA_H - 1, help[i][0], C_KEY); x += strlen(help[i][0]);
        ksnprintf(s, sizeof s, " %s  ", help[i][1]);
        vga_strat(x, VGA_H - 1, s, C_HELP); x += strlen(s);
    }
    vga_set_pos(GUT + cx - coloff, TOPR + cy - rowoff);
}

static int prompt(const char *label, char *out, int max) {
    int n = 0;
    out[0] = 0;
    for (;;) {
        for (int x = 0; x < VGA_W; x++) vga_putat(x, VGA_H - 2, ' ', C_MSG);
        vga_strat(1, VGA_H - 2, label, ATTR(BLACK, YELLOW));
        int lx = 1 + strlen(label) + 1;
        vga_strat(lx, VGA_H - 2, out, ATTR(WHITE, BLACK));
        vga_set_pos(lx + n, VGA_H - 2);
        int c = kbd_getc();
        if (c == '\n') return n > 0;
        if (c == 3 || c == KEY_ESC || c == CTRL('q')) return 0;
        if (c == '\b') { if (n) out[--n] = 0; continue; }
        if (c >= 32 && c < 127 && n < max - 1) { out[n++] = c; out[n] = 0; }
    }
}

static void insert_line(int at, const char *text) {
    if (nl >= ML) { strncpy(msg, "too many lines", sizeof msg); return; }
    memmove(L[at + 1], L[at], (nl - at) * MW);
    strncpy(L[at], text, MW);
    nl++;
}

static void delete_line(int at) {
    if (nl == 1) { L[0][0] = 0; return; }
    memmove(L[at], L[at + 1], (nl - at - 1) * MW);
    nl--;
}

static void find(void) {
    static char q[64];
    char in[64];
    if (!prompt("Find:", in, sizeof in)) { if (!q[0]) { msg[0] = 0; return; } }
    else strncpy(q, in, sizeof q);
    for (int k = 0; k <= nl; k++) {
        int i = (cy + k) % nl;
        const char *start = L[i] + (k == 0 ? cx + 1 : 0);
        if (k == 0 && cx + 1 > llen(i)) continue;
        const char *m = kstrstr(start, q, 1);
        if (m) { cy = i; cx = m - L[i]; ksnprintf(msg, sizeof msg, "found '%s' on line %d  (^F Enter again for next)", q, i + 1); return; }
    }
    ksnprintf(msg, sizeof msg, "'%s' not found", q);
}

int kedit(const char *p) {
    L = kmalloc(ML * MW);
    if (!L) { sh_err("edit: out of memory\n"); return 1; }
    strncpy(path, p, FS_PATH);
    cx = cy = rowoff = coloff = dirty = quit_warn = 0;
    load();
    sh_fullscreen(1);
    vga_fill(C_TEXT);
    vga_cursor_show(1);
    int rc = 0;
    for (;;) {
        draw();
        int c = kbd_getc();
        if (c != CTRL('q')) quit_warn = 0;
        int l = llen(cy);
        switch (c) {
        case CTRL('s'): save(); break;
        case CTRL('q'):
            if (dirty && !quit_warn) { strncpy(msg, "unsaved changes! ^Q again to discard, ^S to save", sizeof msg); quit_warn = 1; break; }
            goto out;
        case CTRL('f'): find(); break;
        case CTRL('g'): {
            char in[12];
            if (prompt("Go to line:", in, sizeof in)) { int n = atoi(in); if (n < 1) n = 1; if (n > nl) n = nl; cy = n - 1; cx = 0; }
            msg[0] = 0;
            break;
        }
        case CTRL('k'): strncpy(clip, L[cy], MW); has_clip = 1; delete_line(cy); if (cy >= nl) cy = nl - 1; cx = 0; dirty = 1; strncpy(msg, "cut line", sizeof msg); break;
        case CTRL('u'): if (has_clip) { insert_line(cy, clip); cx = 0; dirty = 1; } break;
        case CTRL('d'): { char t[MW]; strncpy(t, L[cy], MW); insert_line(cy + 1, t); cy++; dirty = 1; break; }
        case KEY_UP:    if (cy > 0) cy--; break;
        case KEY_DOWN:  if (cy < nl - 1) cy++; break;
        case KEY_LEFT:  if (cx > 0) cx--; else if (cy > 0) { cy--; cx = llen(cy); } break;
        case KEY_RIGHT: if (cx < l) cx++; else if (cy < nl - 1) { cy++; cx = 0; } break;
        case KEY_HOME:  case CTRL('a'): cx = 0; break;
        case KEY_END:   case CTRL('e'): cx = l; break;
        case KEY_PGUP:  cy -= ROWS; if (cy < 0) cy = 0; break;
        case KEY_PGDN:  cy += ROWS; if (cy > nl - 1) cy = nl - 1; break;
        case '\n': {
            if (nl >= ML) break;
            int ind = 0;
            while (L[cy][ind] == ' ' && ind < cx) ind++;
            char t[MW];
            memset(t, ' ', ind);
            strncpy(t + ind, L[cy] + cx, MW - ind);
            L[cy][cx] = 0;
            insert_line(cy + 1, t);
            cy++; cx = ind; dirty = 1;
            break;
        }
        case '\b':
            if (cx > 0) { memmove(L[cy] + cx - 1, L[cy] + cx, l - cx + 1); cx--; dirty = 1; }
            else if (cy > 0) {
                int pl = llen(cy - 1);
                if (pl + l < MW) { memcpy(L[cy - 1] + pl, L[cy], l + 1); delete_line(cy); cy--; cx = pl; dirty = 1; }
            }
            break;
        case KEY_DEL:
            if (cx < l) { memmove(L[cy] + cx, L[cy] + cx + 1, l - cx); dirty = 1; }
            else if (cy < nl - 1 && l + llen(cy + 1) < MW) { memcpy(L[cy] + l, L[cy + 1], llen(cy + 1) + 1); delete_line(cy + 1); dirty = 1; }
            break;
        case '\t':
            for (int k = 0; k < 4 && llen(cy) < MW - 1; k++) {
                int ll = llen(cy);
                memmove(L[cy] + cx + 1, L[cy] + cx, ll - cx + 1); L[cy][cx++] = ' ';
            }
            dirty = 1;
            break;
        default:
            if (c >= 32 && c < 127 && l < MW - 1) {
                memmove(L[cy] + cx + 1, L[cy] + cx, l - cx + 1);
                L[cy][cx++] = (char)c;
                dirty = 1;
            }
        }
        if (cx > llen(cy)) cx = llen(cy);
    }
out:
    kfree(L);
    L = NULL;
    sh_fullscreen(0);
    sh_apply_theme(sh_theme);
    return rc;
}
