#include "shell.h"

/* ksh - the krill shell: parser, pipelines, redirection, variables, aliases,
   history, line editor with completion + reverse search, status bar. */

char sh_cwd[FS_PATH] = "/reef";
int  sh_status;
const char *sh_in;
size_t sh_inlen;

/* ================= output ================= */

struct obuf { char *b; size_t len, cap; };
static struct obuf *cap_out, *cap_err;

static void ob_append(struct obuf *o, const char *s, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 256;
        while (nc < o->len + n + 1) nc *= 2;
        char *nb = krealloc(o->b, nc);
        if (!nb) return;
        o->b = nb; o->cap = nc;
    }
    memcpy(o->b + o->len, s, n);
    o->len += n;
    o->b[o->len] = 0;
}

int  sh_tty(void) { return cap_out == NULL; }
void sh_write(const char *s, size_t n) {
    if (cap_out) ob_append(cap_out, s, n);
    else for (size_t i = 0; i < n; i++) vga_putc(s[i]);
}
void sh_putc(char c) { sh_write(&c, 1); }
void sh_puts(const char *s) { sh_write(s, strlen(s)); }

void sh_printf(const char *fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sh_write(buf, n < (int)sizeof buf ? (size_t)n : sizeof buf - 1);
}

void sh_cprintf(u8 fg, const char *fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (cap_out) sh_puts(buf);
    else cprintf(fg, "%s", buf);
}

void sh_err(const char *fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt);
    kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (cap_err) ob_append(cap_err, buf, strlen(buf));
    else cprintf(sh_theme->err, "%s", buf);
}

/* run a line with stdout and stderr collected into a buffer (for claude) */
char *sh_capture(const char *line, size_t *len, int *rc) {
    struct obuf ob = {0}, *so = cap_out, *se = cap_err;
    const char *si = sh_in; size_t sl = sh_inlen;
    cap_out = cap_err = &ob;
    sh_in = NULL; sh_inlen = 0;
    *rc = sh_run_line(line, 1);
    cap_out = so; cap_err = se;
    sh_in = si; sh_inlen = sl;
    if (!ob.b) ob_append(&ob, "", 0);
    *len = ob.len;
    return ob.b;
}

/* ================= input helpers ================= */

char *sh_slurp(int argc, char **argv, int first, size_t *len, const char *who) {
    struct obuf ob = {0};
    if (first >= argc) {
        if (!sh_in) { sh_err("%s: no input (give a file, or pipe something in)\n", who); return NULL; }
        ob_append(&ob, sh_in, sh_inlen);
    }
    for (int i = first; i < argc; i++) {
        char p[FS_PATH]; size_t l;
        const char *d = NULL;
        if (!sh_resolve(argv[i], p)) d = fs_read(p, &l);
        if (!d) {
            sh_err("%s: %s: %s\n", who, argv[i], fs_stat(p) == FS_DIR ? "is a directory" : "no such file");
            kfree(ob.b);
            return NULL;
        }
        ob_append(&ob, d, l);
    }
    if (!ob.b) ob_append(&ob, "", 0);
    *len = ob.len;
    return ob.b;
}

int sh_lines(char *buf, size_t len, char ***out) {
    int count = 1;
    for (size_t i = 0; i < len; i++) count += buf[i] == '\n';
    char **ls = kmalloc(sizeof(char *) * (count + 1));
    int n = 0;
    char *start = buf;
    for (size_t i = 0; i < len; i++)
        if (buf[i] == '\n') { buf[i] = 0; ls[n++] = start; start = buf + i + 1; }
    if (start < buf + len) ls[n++] = start;
    *out = ls;
    return n;
}

int sh_resolve(const char *in, char *out) { return fs_normalize(sh_cwd, in, out); }

void sh_display_path(const char *path, char *out, size_t n) {
    const char *home = env_get("HOME");
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(path, home, hl) && (path[hl] == '/' || !path[hl]))
        ksnprintf(out, n, "~%s", path + hl);
    else strncpy(out, path, n);
}

/* Ctrl+C check that doesn't eat what the user is typing ahead */
int sh_interrupted(void) { return kbd_take_ctrl_c(); }

/* ================= variables & aliases ================= */

struct kv { char n[24]; char v[160]; int used; };
static struct kv envs[48], aliases[48];

static struct kv *kv_find(struct kv *t, const char *name) {
    for (int i = 0; i < 48; i++) if (t[i].used && !strcmp(t[i].n, name)) return &t[i];
    return NULL;
}
static int kv_set(struct kv *t, const char *name, const char *val) {
    if (!*name || strlen(name) >= 24) return -1;
    struct kv *k = kv_find(t, name);
    for (int i = 0; i < 48 && !k; i++) if (!t[i].used) k = &t[i];
    if (!k) return -1;
    strncpy(k->n, name, 24);
    strncpy(k->v, val, 160);
    k->used = 1;
    return 0;
}
static int kv_unset(struct kv *t, const char *name) {
    struct kv *k = kv_find(t, name);
    if (!k) return -1;
    k->used = 0;
    return 0;
}
static int kv_iter(struct kv *t, int i, const char **n, const char **v) {
    if (i < 0 || i >= 48 || !t[i].used) return 0;
    *n = t[i].n; *v = t[i].v;
    return 1;
}

const char *env_get(const char *name) {
    static char tmp[24];
    if (!strcmp(name, "PWD")) return sh_cwd;
    if (!strcmp(name, "RANDOM")) { ksnprintf(tmp, sizeof tmp, "%u", krand() % 32768); return tmp; }
    if (!strcmp(name, "UPTIME")) { ksnprintf(tmp, sizeof tmp, "%u", timer_ticks() / HZ); return tmp; }
    if (!strcmp(name, "THEME")) return sh_theme->name;
    struct kv *k = kv_find(envs, name);
    return k ? k->v : NULL;
}
int env_set(const char *n, const char *v) { return kv_set(envs, n, v); }
int env_unset(const char *n) { return kv_unset(envs, n); }
int env_iter(int i, const char **n, const char **v) { return kv_iter(envs, i, n, v); }
const char *alias_get(const char *n) { struct kv *k = kv_find(aliases, n); return k ? k->v : NULL; }
int alias_set(const char *n, const char *v) { return kv_set(aliases, n, v); }
int alias_unset(const char *n) { return kv_unset(aliases, n); }
int alias_iter(int i, const char **n, const char **v) { return kv_iter(aliases, i, n, v); }

/* ================= history ================= */

static char hist[HIST][LINE];
static int hist_n;

int  hist_count(void) { return hist_n; }
int  hist_first(void) { return hist_n > HIST ? hist_n - HIST : 0; }
const char *hist_get(int i) { return i >= hist_first() && i < hist_n ? hist[i % HIST] : NULL; }
void hist_clear(void) { hist_n = 0; }
static void hist_add(const char *l) {
    if (!*l) return;
    if (hist_n && !strcmp(hist[(hist_n - 1) % HIST], l)) return;
    strncpy(hist[hist_n++ % HIST], l, LINE);
}

static int isname(int c) { return c == '_' || isdigit(c) || ((c | 32) >= 'a' && (c | 32) <= 'z'); }

/* !! = last command, !n = command n, !abc = last command starting with abc */
static int hist_expand(const char *in, char *out, size_t n) {
    size_t o = 0; int changed = 0;
    for (const char *p = in; *p; ) {
        const char *rep = NULL;
        if (p[0] == '!' && p[1] == '!') { rep = hist_get(hist_n - 1); p += 2; if (!rep) return -1; }
        else if (p[0] == '!' && isdigit(p[1])) {
            rep = hist_get(atoi(p + 1) - 1);
            p++; while (isdigit(*p)) p++;
            if (!rep) return -1;
        } else if (p[0] == '!' && isname(p[1]) && (p == in || p[-1] == ' ')) {
            const char *s = p + 1; size_t l = 0;
            while (isname(s[l])) l++;
            for (int i = hist_n - 1; i >= hist_first() && !rep; i--) if (!strncmp(hist_get(i), s, l)) rep = hist_get(i);
            if (!rep) return -1;
            p = s + l;
        }
        if (rep) { changed = 1; for (; *rep && o + 1 < n; rep++) out[o++] = *rep; }
        else if (o + 1 < n) out[o++] = *p++;
        else p++;
    }
    out[o] = 0;
    return changed;
}

/* ================= tokenizer ================= */

enum { T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_GT, T_GTGT, T_LT };
struct tok { int type; const char *s; size_t len; };

static int is_term(const char *p) {
    return !*p || *p == ' ' || *p == '\t' || *p == '|' || *p == ';' || *p == '>' || *p == '<' || (p[0] == '&' && p[1] == '&');
}

static int tokenize(const char *p, struct tok *t, int max) {
    int n = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') break;
        if (n >= max) return -1;
        struct tok *k = &t[n++];
        k->s = p;
        if (p[0] == '&' && p[1] == '&') { k->type = T_AND; p += 2; continue; }
        if (p[0] == '|' && p[1] == '|') { k->type = T_OR; p += 2; continue; }
        if (p[0] == '>' && p[1] == '>') { k->type = T_GTGT; p += 2; continue; }
        if (*p == '|') { k->type = T_PIPE; p++; continue; }
        if (*p == ';') { k->type = T_SEMI; p++; continue; }
        if (*p == '>') { k->type = T_GT; p++; continue; }
        if (*p == '<') { k->type = T_LT; p++; continue; }
        k->type = T_WORD;
        while (!is_term(p)) {
            if (*p == '\'') { p++; while (*p && *p != '\'') p++; if (*p) p++; }
            else if (*p == '"') { p++; while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; } if (*p) p++; }
            else if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        k->len = p - k->s;
    }
    return n;
}

/* ================= word expansion ================= */

struct arena { char *b; size_t len, cap; int full; };
static void a_putc(struct arena *a, char c) { if (a->len + 1 < a->cap) a->b[a->len++] = c; else a->full = 1; }
static void a_puts(struct arena *a, const char *s) { while (*s) a_putc(a, *s++); }

static void expand_var(const char **pp, const char *end, struct arena *a) {
    const char *p = *pp;
    char name[24]; int n = 0;
    if (p < end && *p == '?') {
        char tmp[16]; ksnprintf(tmp, sizeof tmp, "%d", sh_status);
        a_puts(a, tmp); *pp = p + 1; return;
    }
    if (p < end && *p == '{') {
        p++;
        while (p < end && *p != '}' && *p != '"') { if (n < 23) name[n++] = *p; p++; }
        if (p < end && *p == '}') p++;
    } else while (p < end && isname(*p)) { if (n < 23) name[n++] = *p; p++; }
    name[n] = 0;
    *pp = p;
    if (!n) { a_putc(a, '$'); return; }
    const char *v = env_get(name);
    if (v) a_puts(a, v);
}

/* returns the expanded word in the arena; *glob set if it has unquoted * or ? */
static char *expand_word(const char *p, size_t len, struct arena *a, int *glob) {
    const char *end = p + len;
    char *start = a->b + a->len;
    *glob = 0;
    if (p < end && *p == '~' && (p + 1 == end || p[1] == '/')) {
        const char *h = env_get("HOME");
        a_puts(a, h ? h : "/");
        p++;
    }
    while (p < end) {
        if (*p == '\'') { p++; while (p < end && *p != '\'') a_putc(a, *p++); p++; }
        else if (*p == '"') {
            p++;
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) { a_putc(a, p[1]); p += 2; }
                else if (*p == '$') { p++; expand_var(&p, end, a); }
                else a_putc(a, *p++);
            }
            p++;
        }
        else if (*p == '\\' && p + 1 < end) { a_putc(a, p[1]); p += 2; }
        else if (*p == '$') { p++; expand_var(&p, end, a); }
        else { if (*p == '*' || *p == '?') *glob = 1; a_putc(a, *p++); }
    }
    a_putc(a, 0);
    return start;
}

static int wmatch(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') {
        for (;;) { if (wmatch(p + 1, s)) return 1; if (!*s) return 0; s++; }
    }
    if (*s && (*p == '?' || *p == *s)) return wmatch(p + 1, s + 1);
    return 0;
}

static void sort_strs(char **v, int n) {
    for (int i = 1; i < n; i++) {
        char *k = v[i]; int j = i - 1;
        while (j >= 0 && strcmp(v[j], k) > 0) { v[j + 1] = v[j]; j--; }
        v[j + 1] = k;
    }
}

#define MAXARGS 64
#define MAXSTAGES 8
#define MAXOWNED 256

static int expand_glob(char *w, char **argv, int argc, char **owned, int *nowned) {
    char *slash = strrchr(w, '/');
    char dirpart[FS_PATH], dir[FS_PATH];
    const char *pat = w;
    dirpart[0] = 0;
    if (slash) {
        size_t dl = slash - w + 1;
        if (dl >= FS_PATH) goto literal;
        memcpy(dirpart, w, dl); dirpart[dl] = 0;
        pat = slash + 1;
    }
    if (strchr(dirpart, '*') || strchr(dirpart, '?')) goto literal;
    if (sh_resolve(dirpart[0] ? dirpart : ".", dir) || fs_stat(dir) != FS_DIR) goto literal;
    {
        char *found[MAXARGS]; int nf = 0;
        int it = 0, isdir; const char *name; size_t sz;
        while (nf < MAXARGS && fs_next_child(dir, &it, &name, &isdir, &sz)) {
            if (name[0] == '.' && pat[0] != '.') continue;
            if (!wmatch(pat, name)) continue;
            if (*nowned >= MAXOWNED) break;
            size_t l = strlen(dirpart) + strlen(name) + 1;
            char *s = kmalloc(l);
            ksnprintf(s, l, "%s%s", dirpart, name);
            found[nf++] = s;
            owned[(*nowned)++] = s;
        }
        if (!nf) goto literal;
        sort_strs(found, nf);
        for (int i = 0; i < nf && argc < MAXARGS - 1; i++) argv[argc++] = found[i];
        return argc;
    }
literal:
    argv[argc++] = w;
    return argc;
}

/* ================= execution ================= */

static const char *expanding[8];
static int nexpanding;

static int run_simple(int argc, char **argv, int depth) {
    if (!argc) return 0;
    argv[argc] = NULL;

    char *eq = strchr(argv[0], '=');
    if (eq && eq != argv[0] && argc == 1) {
        int ok = 1;
        for (char *c = argv[0]; c < eq; c++) if (!isname(*c)) ok = 0;
        if (ok) { *eq = 0; int r = env_set(argv[0], eq + 1); *eq = '='; return r ? 1 : 0; }
    }

    const char *al = alias_get(argv[0]);
    int busy = 0;
    for (int i = 0; i < nexpanding; i++) if (!strcmp(expanding[i], argv[0])) busy = 1;
    if (al && !busy && nexpanding < 8) {
        size_t need = strlen(al) + 1;
        for (int i = 1; i < argc; i++) need += strlen(argv[i]) * 4 + 3;
        char *line = kmalloc(need);
        size_t o = 0;
        for (const char *s = al; *s; ) line[o++] = *s++;
        for (int i = 1; i < argc; i++) {
            line[o++] = ' '; line[o++] = '\'';
            for (const char *s = argv[i]; *s; s++) {
                if (*s == '\'') { memcpy(line + o, "'\\''", 4); o += 4; }
                else line[o++] = *s;
            }
            line[o++] = '\'';
        }
        line[o] = 0;
        expanding[nexpanding++] = argv[0];
        int rc = sh_run_line(line, depth + 1);
        nexpanding--;
        kfree(line);
        return rc;
    }

    const struct cmd *c = sh_find_cmd(argv[0]);
    if (c) return c->fn(argc, argv);
    int hidden = sh_hidden_cmd(argc, argv);
    if (hidden >= 0) return hidden;

    char p[FS_PATH];
    if (!sh_resolve(argv[0], p) && fs_stat(p) == FS_FILE) {
        size_t l = strlen(p);
        if (strchr(argv[0], '/') || (l > 4 && !strcmp(p + l - 4, ".ksh"))) return sh_run_script(p, depth + 1);
    }
    sh_err("ksh: %s: command not found", argv[0]);
    if (cap_err) sh_err("\n");
    else cprintf(DGRAY, "  (try 'help')\n");
    return 127;
}

static int run_pipeline(struct tok *t, int a, int b, int depth) {
    char **av = kmalloc(sizeof(char *) * MAXSTAGES * MAXARGS);
    char **owned = kmalloc(sizeof(char *) * MAXOWNED);
    int argcs[MAXSTAGES] = {0}, nst = 1, nowned = 0, rc = 0, append = 0;
    const char *inpath = NULL, *outpath = NULL;
    struct arena ar = { kmalloc(8192), 0, 8192, 0 };
    const char *saved_in = sh_in; size_t saved_len = sh_inlen;
    char *carry = NULL;

    for (int i = a; i < b; i++) {
        struct tok *k = &t[i];
        if (k->type == T_PIPE) {
            if (!argcs[nst - 1] || nst == MAXSTAGES) { sh_err("ksh: syntax error near '|'\n"); rc = 2; goto out; }
            nst++;
            continue;
        }
        if (k->type == T_GT || k->type == T_GTGT || k->type == T_LT) {
            if (i + 1 >= b || t[i + 1].type != T_WORD) { sh_err("ksh: expected a file name after redirect\n"); rc = 2; goto out; }
            int g;
            char *w = expand_word(t[i + 1].s, t[i + 1].len, &ar, &g);
            if (k->type == T_LT) inpath = w; else { outpath = w; append = k->type == T_GTGT; }
            i++;
            continue;
        }
        char **argv = av + (nst - 1) * MAXARGS;
        if (argcs[nst - 1] >= MAXARGS - 1) continue;
        int glob;
        char *w = expand_word(k->s, k->len, &ar, &glob);
        int raw = argcs[nst - 1] > 0 && !strcmp(argv[0], "calc");   /* calc keeps * as multiply */
        if (glob && !raw) argcs[nst - 1] = expand_glob(w, argv, argcs[nst - 1], owned, &nowned);
        else argv[argcs[nst - 1]++] = w;
    }
    if (ar.full) { sh_err("ksh: line too long after expansion\n"); rc = 2; goto out; }
    if (!argcs[nst - 1] && nst > 1) { sh_err("ksh: syntax error: nothing after '|'\n"); rc = 2; goto out; }

    const char *in = sh_in; size_t inlen = sh_inlen;
    if (inpath) {
        char p[FS_PATH];
        in = NULL;
        if (!sh_resolve(inpath, p)) in = fs_read(p, &inlen);
        if (!in) { sh_err("ksh: %s: no such file\n", inpath); rc = 1; goto out; }
    }

    struct obuf *parent = cap_out;
    for (int s = 0; s < nst; s++) {
        int last = s == nst - 1;
        struct obuf ob = {0};
        cap_out = (!last || outpath) ? &ob : parent;
        sh_in = in; sh_inlen = inlen;
        rc = run_simple(argcs[s], av + s * MAXARGS, depth);
        cap_out = parent;
        kfree(carry); carry = NULL;
        if (!last || outpath) { carry = ob.b; in = ob.b ? ob.b : ""; inlen = ob.len; }
    }
    if (outpath) {
        char p[FS_PATH];
        int e = sh_resolve(outpath, p);
        if (!e) e = fs_write(p, in ? in : "", in ? inlen : 0, append);
        if (e) { sh_err("ksh: %s: %s\n", outpath, fs_strerror(e)); rc = 1; }
    }
out:
    kfree(carry);
    for (int i = 0; i < nowned; i++) kfree(owned[i]);
    kfree(owned);
    kfree(av);
    kfree(ar.b);
    sh_in = saved_in; sh_inlen = saved_len;
    return rc;
}

int sh_run_line(const char *line, int depth) {
    if (depth > 16) { sh_err("ksh: too much nesting\n"); return 1; }
    struct tok *t = kmalloc(sizeof(struct tok) * 128);
    int n = tokenize(line, t, 128), rc = sh_status;
    if (n < 0) { sh_err("ksh: too many words\n"); kfree(t); return sh_status = 2; }
    int i = 0, prev = T_SEMI;
    while (i < n) {
        int j = i;
        while (j < n && t[j].type != T_AND && t[j].type != T_OR && t[j].type != T_SEMI) j++;
        if (j == i) {
            if (t[j].type != T_SEMI) { sh_err("ksh: syntax error near '%s'\n", t[j].type == T_AND ? "&&" : "||"); rc = 2; break; }
            i++; continue;
        }
        if (j < n && t[j].type != T_SEMI && j + 1 >= n) { sh_err("ksh: syntax error: line ends with '%s'\n", t[j].type == T_AND ? "&&" : "||"); rc = 2; break; }
        int run = prev == T_SEMI || (prev == T_AND && rc == 0) || (prev == T_OR && rc != 0);
        if (run) { rc = run_pipeline(t, i, j, depth); sh_status = rc; }
        prev = j < n ? t[j].type : T_SEMI;
        i = j + 1;
    }
    kfree(t);
    return sh_status = rc;
}

int sh_run_script(const char *path, int depth) {
    size_t len;
    const char *d = fs_read(path, &len);
    if (!d) { sh_err("ksh: %s: cannot read script\n", path); return 1; }
    char *copy = kmalloc(len + 1);
    memcpy(copy, d, len); copy[len] = 0;
    char **ls;
    int n = sh_lines(copy, len, &ls), rc = 0;
    for (int i = 0; i < n; i++) {
        if (sh_interrupted()) { sh_err("^C script interrupted\n"); rc = 130; break; }
        rc = sh_run_line(ls[i], depth);
    }
    kfree(ls);
    kfree(copy);
    return rc;
}

const struct cmd *sh_find_cmd(const char *name) {
    for (int i = 0; i < sh_ncmds; i++) if (!strcmp(sh_cmds[i].name, name)) return &sh_cmds[i];
    return NULL;
}

/* ================= themes & status bar ================= */

const struct theme sh_themes[] = {
    /* name     fg      bg      bar_fg  bar_bg  acc_fg  acc_bg   user    path    ok      err */
    { "ocean",  LGRAY,  BLACK,  WHITE,  BLUE,   BLACK,  LCYAN,   PINK,   LBLUE,  LGREEN, LRED },
    { "deep",   WHITE,  BLUE,   BLACK,  LCYAN,  WHITE,  MAGENTA, YELLOW, LCYAN,  LGREEN, LRED },
    { "coral",  WHITE,  BLACK,  BLACK,  LRED,   BLACK,  YELLOW,  LRED,   YELLOW, LGREEN, LRED },
    { "kelp",   GREEN,  BLACK,  BLACK,  GREEN,  BLACK,  LGREEN,  LGREEN, GREEN,  LGREEN, LRED },
    { "paper",  BLACK,  WHITE,  WHITE,  DGRAY,  BLACK,  YELLOW,  RED,    BLUE,   GREEN,  RED  },
    { "mono",   LGRAY,  BLACK,  BLACK,  LGRAY,  BLACK,  WHITE,   WHITE,  LGRAY,  LGRAY,  WHITE },
};
const int sh_nthemes = sizeof sh_themes / sizeof sh_themes[0];
const struct theme *sh_theme = &sh_themes[0];

static int fullscreen;
void sh_fullscreen(int on) {
    fullscreen = on;
    vga_set_top(on ? 0 : 1);
}

void sh_apply_theme(const struct theme *t) {
    sh_theme = t;
    vga_setcolor(t->fg, t->bg);
    vga_fill(ATTR(t->fg, t->bg));
    sh_status_draw();
}

void sh_status_draw(void) {
    if (fullscreen) return;
    const struct theme *th = sh_theme;
    u8 bar = ATTR(th->bar_fg, th->bar_bg), acc = ATTR(th->acc_fg, th->acc_bg);
    for (int x = 0; x < VGA_W; x++) vga_putat(x, 0, ' ', bar);
    char s[96], path[FS_PATH];
    ksnprintf(s, sizeof s, " \xF7 KRILL %s ", KRILL_VERSION);
    vga_strat(0, 0, s, acc);
    int x = strlen(s);
    sh_display_path(sh_cwd, path, sizeof path);
    if (strlen(path) > 20) { path[17] = '.'; path[18] = '.'; path[19] = '.'; path[20] = 0; }
    u32 up = timer_ticks() / HZ;
    ksnprintf(s, sizeof s, " %s \xB3 up %u:%02u:%02u \xB3 heap %uK \xB3 %d nodes%s", path,
              up / 3600, (up / 60) % 60, up % 60, (heap_used() + 1023) / 1024, fs_count(),
              kbd_caps() ? " \xB3 CAPS" : "");
    vga_strat(x, 0, s, bar);
    if (claude_online()) {
        x += strlen(s);
        vga_strat(x, 0, " \xB3 ", bar);
        vga_strat(x + 3, 0, "\x04 claude", ATTR(LCYAN, th->bar_bg));
        u32 t = claude_tokens();
        if (t) {   /* tokens used in this conversation, like Claude Code */
            char k[16];
            if (t < 1000) ksnprintf(k, sizeof k, " %u tok", t);
            else if (t < 1000000) ksnprintf(k, sizeof k, " %u.%uk tok", t / 1000, (t % 1000) / 100);
            else ksnprintf(k, sizeof k, " %u.%uM tok", t / 1000000, (t % 1000000) / 100000);
            vga_strat(x + 11, 0, k, bar);
        }
    }
    int y, mo, d, h, mi, se;
    rtc_read(&y, &mo, &d, &h, &mi, &se);
    ksnprintf(s, sizeof s, " %02d:%02d:%02d ", h, mi, se);
    vga_strat(VGA_W - strlen(s), 0, s, acc);
}

static u32 last_draw;
static void idle(void) {
    if (timer_ticks() - last_draw >= HZ / 2) { last_draw = timer_ticks(); sh_status_draw(); }
}

/* ================= line editor ================= */

static char ed[LINE];
static int ed_len, ed_pos;
static int psx, psy, last_extent;
static char plain_prompt[160];

static int put_prompt(void) {
    const struct theme *th = sh_theme;
    char st[16] = "", path[FS_PATH];
    sh_display_path(sh_cwd, path, sizeof path);
    if (sh_status) { ksnprintf(st, sizeof st, "[%d] ", sh_status); cprintf(th->err, "%s", st); }
    cprintf(th->user, "krill");
    cprintf(th->fg, ":");
    cprintf(th->path, "%s", path);
    cprintf(th->fg, "$ ");
    ksnprintf(plain_prompt, sizeof plain_prompt, "%skrill:%s$ ", st, path);
    return strlen(plain_prompt);
}

/* repaint prompt (or a label) + body, then put the cursor at body[cur] */
static void repaint(const char *label, const char *body, int cur) {
    vga_view_reset();
    vga_mute_serial(1);
    vga_set_pos(psx, psy);
    int n;
    if (label) { cprintf(YELLOW, "%s", label); n = strlen(label); }
    else n = put_prompt();
    int bodyoff = n, bl = strlen(body);
    vga_puts(body);
    n += bl;
    int pad = last_extent > n ? last_extent - n : 0;
    for (int i = 0; i < pad; i++) vga_putc(' ');
    last_extent = n;
    int ex, ey;
    vga_get_pos(&ex, &ey);
    int expect = psy * VGA_W + psx + n + pad, actual = ey * VGA_W + ex;
    if (actual < expect) psy -= (expect - actual) / VGA_W;
    int lin = psy * VGA_W + psx + bodyoff + cur;
    if (lin >= VGA_W * VGA_H) lin = VGA_W * VGA_H - 1;
    vga_set_pos(lin % VGA_W, lin / VGA_W);
    vga_mute_serial(0);
    serial_puts("\r\033[K");
    serial_puts(label ? label : plain_prompt);
    serial_puts(body);
    if (bl > cur) { char e[16]; ksnprintf(e, sizeof e, "\033[%dD", bl - cur); serial_puts(e); }
}

static void ed_insert(const char *s) {
    int l = strlen(s);
    if (ed_len + l >= LINE) return;
    memmove(ed + ed_pos + l, ed + ed_pos, ed_len - ed_pos + 1);
    memcpy(ed + ed_pos, s, l);
    ed_pos += l; ed_len += l;
}

static void complete(void) {
    int ws = ed_pos;
    while (ws > 0 && !strchr(" |;<>", ed[ws - 1])) ws--;
    char word[LINE];
    int wl = ed_pos - ws;
    memcpy(word, ed + ws, wl); word[wl] = 0;
    int j = ws - 1;
    while (j >= 0 && ed[j] == ' ') j--;
    char *slash = strrchr(word, '/');
    int cmdpos = (j < 0 || strchr("|;&", ed[j])) && !slash;

    static char mbuf[64][FS_PATH];
    char *m[64];
    int nm = 0, base_off = 0;
    if (cmdpos) {
        for (int i = 0; i < sh_ncmds && nm < 64; i++)
            if (!strncmp(sh_cmds[i].name, word, wl)) { ksnprintf(mbuf[nm], FS_PATH, "%s ", sh_cmds[i].name); m[nm] = mbuf[nm]; nm++; }
        const char *n, *v;
        for (int i = 0; i < 48 && nm < 64; i++)
            if (alias_iter(i, &n, &v) && !strncmp(n, word, wl) && !sh_find_cmd(n)) { ksnprintf(mbuf[nm], FS_PATH, "%s ", n); m[nm] = mbuf[nm]; nm++; }
    } else {
        char dirpart[FS_PATH] = "", dir[FS_PATH];
        const char *base = word;
        if (slash) { int dl = slash - word + 1; memcpy(dirpart, word, dl); dirpart[dl] = 0; base = slash + 1; }
        base_off = base - word;
        const char *dp = dirpart;
        char tmp[FS_PATH];
        if (dirpart[0] == '~') { const char *h = env_get("HOME"); ksnprintf(tmp, sizeof tmp, "%s%s", h ? h : "/", dirpart + 1); dp = tmp; }
        if (!sh_resolve(dp[0] ? dp : ".", dir) && fs_stat(dir) == FS_DIR) {
            int it = 0, isdir; const char *name; size_t sz, bl = strlen(base);
            while (nm < 64 && fs_next_child(dir, &it, &name, &isdir, &sz))
                if (!strncmp(name, base, bl)) { ksnprintf(mbuf[nm], FS_PATH, "%s%s", name, isdir ? "/" : " "); m[nm] = mbuf[nm]; nm++; }
        }
    }
    if (!nm) return;
    sort_strs(m, nm);
    size_t cp = strlen(m[0]);
    for (int i = 1; i < nm; i++) {
        size_t k = 0;
        while (k < cp && m[i][k] == m[0][k]) k++;
        cp = k;
    }
    size_t have = wl - base_off;
    if (cp > have) {
        char ins[FS_PATH];
        memcpy(ins, m[0] + have, cp - have); ins[cp - have] = 0;
        ed_insert(ins);
        return;
    }
    if (nm == 1) return;
    repaint(NULL, ed, ed_len);
    vga_putc('\n');
    size_t w = 0;
    for (int i = 0; i < nm; i++) if (strlen(m[i]) > w) w = strlen(m[i]);
    w += 2;
    int cols = VGA_W / w; if (cols < 1) cols = 1;
    for (int i = 0; i < nm; i++) {
        size_t l = strlen(m[i]);
        int dir = m[i][l - 1] == '/';
        if (m[i][l - 1] == ' ') m[i][--l] = 0;
        cprintf(dir ? sh_theme->path : (cmdpos ? LCYAN : sh_theme->fg), "%s", m[i]);
        if ((i + 1) % cols == 0 || i == nm - 1) vga_putc('\n');
        else for (size_t k = l; k < w; k++) vga_putc(' ');
    }
    vga_get_pos(&psx, &psy);
    last_extent = 0;
}

static int hist_find(int from, const char *q) {
    for (int i = from; i >= hist_first(); i--) if (kstrstr(hist_get(i), q, 0)) return i;
    return -1;
}

/* Ctrl+R: returns 1 = run it, 0 = keep editing */
static int rsearch(void) {
    char q[64] = "";
    int ql = 0, match = hist_find(hist_n - 1, q);
    for (;;) {
        char label[96];
        ksnprintf(label, sizeof label, "(reverse-i-search)`%s'%s: ", q, match < 0 ? " [none]" : "");
        const char *body = match >= 0 ? hist_get(match) : "";
        repaint(label, body, strlen(body));
        int c = kbd_getc();
        if (c == CTRL('r')) { int m = match >= 0 ? hist_find(match - 1, q) : -1; if (m >= 0) match = m; continue; }
        if (c == '\b') { if (ql) q[--ql] = 0; match = hist_find(hist_n - 1, q); continue; }
        if (c >= 32 && c < 127 && ql < 60) { q[ql++] = c; q[ql] = 0; match = hist_find(hist_n - 1, q); continue; }
        if (c == 3 || c == KEY_ESC || c == CTRL('g')) return 0;
        if (match >= 0) { strncpy(ed, body, LINE); ed_len = ed_pos = strlen(ed); }
        return c == '\n';
    }
}

/* returns -1 on Ctrl+C */
static int readline(char *out) {
    ed_len = ed_pos = 0; ed[0] = 0;
    int x, y; vga_get_pos(&x, &y);
    if (x) vga_putc('\n');
    vga_get_pos(&psx, &psy);
    last_extent = 0;
    repaint(NULL, ed, 0);
    int hpos = hist_n;
    char draft[LINE] = "";
    for (;;) {
        int c = kbd_getc();
        int page = VGA_H - vga_get_top() - 2;
        if (c == KEY_PGUP) { vga_view_scroll(page); continue; }
        if (c == KEY_PGDN) { vga_view_scroll(-page); continue; }
        switch (c) {
        case '\n': goto done;
        case 3:
            repaint(NULL, ed, ed_len);
            cprintf(DGRAY, "^C\n");
            out[0] = 0;
            return -1;
        case '\b':
            if (ed_pos) { memmove(ed + ed_pos - 1, ed + ed_pos, ed_len - ed_pos + 1); ed_pos--; ed_len--; }
            break;
        case KEY_DEL: case CTRL('d'):
            if (ed_pos < ed_len) { memmove(ed + ed_pos, ed + ed_pos + 1, ed_len - ed_pos); ed_len--; }
            break;
        case KEY_LEFT:  case CTRL('b'): if (ed_pos) ed_pos--; break;
        case KEY_RIGHT: case CTRL('f'): if (ed_pos < ed_len) ed_pos++; break;
        case KEY_HOME:  case CTRL('a'): ed_pos = 0; break;
        case KEY_END:   case CTRL('e'): ed_pos = ed_len; break;
        case CTRL('u'): memmove(ed, ed + ed_pos, ed_len - ed_pos + 1); ed_len -= ed_pos; ed_pos = 0; break;
        case CTRL('k'): ed[ed_pos] = 0; ed_len = ed_pos; break;
        case CTRL('w'): {
            int s = ed_pos;
            while (s && ed[s - 1] == ' ') s--;
            while (s && ed[s - 1] != ' ') s--;
            memmove(ed + s, ed + ed_pos, ed_len - ed_pos + 1);
            ed_len -= ed_pos - s; ed_pos = s;
            break;
        }
        case CTRL('l'): vga_clear(); vga_get_pos(&psx, &psy); last_extent = 0; break;
        case '\t': complete(); break;
        case CTRL('r'): if (rsearch()) goto done; break;
        case KEY_UP: case KEY_DOWN: {
            int np = hpos + (c == KEY_UP ? -1 : 1);
            if (np < hist_first() || np > hist_n) break;
            if (hpos == hist_n) strncpy(draft, ed, LINE);
            hpos = np;
            strncpy(ed, np == hist_n ? draft : hist_get(np), LINE);
            ed_len = ed_pos = strlen(ed);
            break;
        }
        default:
            if (c >= 32 && c < 127 && ed_len < LINE - 1) {
                memmove(ed + ed_pos + 1, ed + ed_pos, ed_len - ed_pos + 1);
                ed[ed_pos++] = (char)c; ed_len++;
            } else continue;
        }
        repaint(NULL, ed, ed_pos);
    }
done:
    repaint(NULL, ed, ed_len);
    vga_putc('\n');
    strncpy(out, ed, LINE);
    return 0;
}

/* ================= main loop ================= */

static void banner(void) {
    const struct theme *th = sh_theme;
    cprintf(LRED,   "  _  __     _ _ _ \n");
    cprintf(LRED,   " | |/ /_ __(_) | |\n");
    cprintf(PINK,   " | ' /| '__| | | |");  cprintf(th->fg, "   advanced terminal, v" KRILL_VERSION "\n");
    cprintf(PINK,   " | . \\| |  | | | |"); cprintf(DGRAY, "   pipes, redirects, globs, scripts, Tab, Ctrl+R\n");
    cprintf(YELLOW, " |_|\\_\\_|  |_|_|_|");  cprintf(DGRAY, "   PgUp/PgDn scrollback, 'help' for everything\n");
    cprintf(LCYAN,  "                     ? <question>"); cprintf(DGRAY, " asks Claude, who lives here too\n\n");
}

void shell_run(void) {
    int y, mo, d, h, mi, s;
    rtc_read(&y, &mo, &d, &h, &mi, &s);
    ksrand(timer_ticks() ^ (s * 3607) ^ (mi * 59) ^ h);
    sh_fullscreen(0);
    sh_apply_theme(&sh_themes[0]);
    kbd_idle_hook = idle;
    sh_run_script("/etc/krillrc", 1);
    sh_status = 0;
    banner();
    const char *motd = fs_read("/etc/motd", NULL);
    if (motd) cprintf(sh_theme->fg, "%s", motd);

    char line[LINE], exp[LINE];
    for (;;) {
        sh_status_draw();
        if (readline(line) < 0) { sh_status = 130; continue; }
        if (line[0] == '?') { hist_add(line); sh_status = claude_quick(line + 1); continue; }
        if (!strncmp(line, "claude login ", 13) && line[13] && line[13] != ' ' && strcmp(line + 13, "subscription")) {
            hist_add("claude login ********");   /* keep the key out of history */
            sh_status = sh_run_line(line, 0);
            continue;
        }
        int r = hist_expand(line, exp, sizeof exp);
        if (r < 0) { sh_err("ksh: event not found\n"); sh_status = 1; continue; }
        if (r > 0) cprintf(DGRAY, "%s\n", exp);
        hist_add(exp);
        sh_run_line(exp, 0);
    }
}
