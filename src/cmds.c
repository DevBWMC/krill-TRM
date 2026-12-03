#include "shell.h"

/* ================= helpers ================= */

#define USAGE(c) do { sh_err("usage: %s\n", (c)); return 2; } while (0)

static void join(char *out, const char *dir, const char *name) {
    if (!strcmp(dir, "/")) ksnprintf(out, FS_PATH, "/%s", name);
    else ksnprintf(out, FS_PATH, "%s/%s", dir, name);
}

static const char *basename(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static int resolve_or_err(const char *who, const char *in, char *out) {
    int e = sh_resolve(in, out);
    if (e) sh_err("%s: %s: %s\n", who, in, fs_strerror(e));
    return e;
}

static char *join_args(int argc, char **argv, int first) {
    size_t n = 1;
    for (int i = first; i < argc; i++) n += strlen(argv[i]) + 1;
    char *s = kmalloc(n), *p = s;
    for (int i = first; i < argc; i++) {
        size_t l = strlen(argv[i]);
        memcpy(p, argv[i], l); p += l;
        if (i < argc - 1) *p++ = ' ';
    }
    *p = 0;
    return s;
}

/* parse -n N / -N style counts; returns index of first non-option arg */
static int count_opt(int argc, char **argv, int *n) {
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) { *n = atoi(argv[i + 1]); i += 2; }
        else if (isdigit(argv[i][1])) { *n = atoi(argv[i] + 1); i++; }
        else if (argv[i][1] == 'n' && isdigit(argv[i][2])) { *n = atoi(argv[i] + 2); i++; }
        else break;
    }
    return i;
}

struct ent { const char *name; int dir; size_t size; };

static int collect(const char *dir, struct ent *e, int max) {
    int n = 0, it = 0, isdir; const char *name; size_t sz;
    while (n < max && fs_next_child(dir, &it, &name, &isdir, &sz)) { e[n].name = name; e[n].dir = isdir; e[n].size = sz; n++; }
    for (int i = 1; i < n; i++) {
        struct ent k = e[i]; int j = i - 1;
        while (j >= 0 && (e[j].dir < k.dir || (e[j].dir == k.dir && strcmp(e[j].name, k.name) > 0))) { e[j + 1] = e[j]; j--; }
        e[j + 1] = k;
    }
    return n;
}

static u8 name_color(const char *name, int dir) {
    if (dir) return sh_theme->path;
    size_t l = strlen(name);
    if (l > 4 && !strcmp(name + l - 4, ".ksh")) return LGREEN;
    return sh_theme->fg;
}

static const char *krill_art[] = {
    "        .-\"\"\"\"-._      ",
    "   ~~=(    o    )>>    ",
    "       `-.____.-'      ",
    "        /// / / \\      ",
};

/* ================= files ================= */

static int c_pwd(int argc, char **argv) { (void)argc; (void)argv; sh_printf("%s\n", sh_cwd); return 0; }

static char oldpwd[FS_PATH] = "/reef";
static int c_cd(int argc, char **argv) {
    const char *t = argc > 1 ? argv[1] : (env_get("HOME") ?: "/");
    if (!strcmp(t, "-")) { t = oldpwd; sh_printf("%s\n", oldpwd); }
    char p[FS_PATH];
    int e = sh_resolve(t, p);
    if (!e && fs_stat(p) != FS_DIR) e = fs_stat(p) == FS_NONE ? FS_ENOENT : FS_ENOTDIR;
    if (e) { sh_err("cd: %s: %s\n", t, fs_strerror(e)); return 1; }
    strncpy(oldpwd, sh_cwd, FS_PATH);
    strncpy(sh_cwd, p, FS_PATH);
    return 0;
}

static void ls_long(const char *name, int dir, size_t size) {
    sh_printf("%c %7u  ", dir ? 'd' : '-', dir ? 0 : size);
    sh_cprintf(name_color(name, dir), "%s%s", name, dir ? "/" : "");
    sh_putc('\n');
}

static void ls_dir(const char *p, int lng) {
    struct ent *e = kmalloc(sizeof(struct ent) * FS_MAX);
    int n = collect(p, e, FS_MAX);
    if (lng) {
        size_t total = 0;
        for (int i = 0; i < n; i++) { ls_long(e[i].name, e[i].dir, e[i].size); total += e[i].dir ? 0 : e[i].size; }
        sh_cprintf(DGRAY, "%d entries, %u bytes\n", n, total);
    } else if (!sh_tty()) {
        for (int i = 0; i < n; i++) sh_printf("%s\n", e[i].name);
    } else if (n) {
        size_t w = 0;
        for (int i = 0; i < n; i++) if (strlen(e[i].name) + 1 > w) w = strlen(e[i].name) + 1;
        w += 2;
        int cols = VGA_W / w; if (cols < 1) cols = 1;
        for (int i = 0; i < n; i++) {
            sh_cprintf(name_color(e[i].name, e[i].dir), "%s%s", e[i].name, e[i].dir ? "/" : "");
            if ((i + 1) % cols == 0 || i == n - 1) sh_putc('\n');
            else for (size_t k = strlen(e[i].name) + e[i].dir; k < w; k++) sh_putc(' ');
        }
    }
    kfree(e);
}

static int c_ls(int argc, char **argv) {
    int lng = 0, n = 0, rc = 0;
    char *t[32];
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) { for (char *f = argv[i] + 1; *f; f++) if (*f == 'l') lng = 1; }
        else if (n < 32) t[n++] = argv[i];
    }
    if (!n) t[n++] = ".";
    for (int i = 0; i < n; i++) {
        char p[FS_PATH];
        if (resolve_or_err("ls", t[i], p)) { rc = 1; continue; }
        int st = fs_stat(p);
        if (st == FS_NONE) { sh_err("ls: %s: no such file or directory\n", t[i]); rc = 1; continue; }
        if (st == FS_FILE) {
            size_t sz; fs_read(p, &sz);
            if (lng) ls_long(t[i], 0, sz); else { sh_cprintf(name_color(t[i], 0), "%s", t[i]); sh_putc('\n'); }
            continue;
        }
        if (n > 1) sh_cprintf(YELLOW, "%s%s:\n", i ? "\n" : "", t[i]);
        ls_dir(p, lng);
    }
    return rc;
}

static void tree_rec(const char *dir, char *prefix, int *nd, int *nf, int depth) {
    struct ent *e = kmalloc(sizeof(struct ent) * FS_MAX);
    int n = collect(dir, e, FS_MAX);
    for (int i = 0; i < n; i++) {
        int last = i == n - 1;
        sh_cprintf(DGRAY, "%s%s", prefix, last ? "\xC0\xC4\xC4 " : "\xC3\xC4\xC4 ");
        sh_cprintf(name_color(e[i].name, e[i].dir), "%s", e[i].name);
        sh_putc('\n');
        if (e[i].dir) {
            (*nd)++;
            if (depth < 12) {
                char sub[FS_PATH];
                join(sub, dir, e[i].name);
                size_t pl = strlen(prefix);
                memcpy(prefix + pl, last ? "    " : "\xB3   ", 5);
                tree_rec(sub, prefix, nd, nf, depth + 1);
                prefix[pl] = 0;
            }
        } else (*nf)++;
    }
    kfree(e);
}

static int c_tree(int argc, char **argv) {
    char p[FS_PATH];
    const char *t = argc > 1 ? argv[1] : ".";
    if (resolve_or_err("tree", t, p)) return 1;
    if (fs_stat(p) != FS_DIR) { sh_err("tree: %s: not a directory\n", t); return 1; }
    char prefix[80] = "";
    int nd = 0, nf = 0;
    sh_cprintf(LBLUE, "%s\n", t);
    tree_rec(p, prefix, &nd, &nf, 0);
    sh_cprintf(DGRAY, "\n%d directories, %d files\n", nd, nf);
    return 0;
}

static int c_mkdir(int argc, char **argv) {
    int parents = 0, rc = 0, any = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p")) { parents = 1; continue; }
        any = 1;
        char p[FS_PATH];
        if (resolve_or_err("mkdir", argv[i], p)) { rc = 1; continue; }
        if (parents) {
            char part[FS_PATH];
            for (size_t k = 1; k <= strlen(p); k++)
                if (p[k] == '/' || !p[k]) {
                    memcpy(part, p, k); part[k] = 0;
                    if (fs_stat(part) == FS_NONE) { int e = fs_mkdir(part); if (e) { sh_err("mkdir: %s: %s\n", part, fs_strerror(e)); rc = 1; break; } }
                    else if (fs_stat(part) != FS_DIR) { sh_err("mkdir: %s: not a directory\n", part); rc = 1; break; }
                }
        } else {
            int e = fs_mkdir(p);
            if (e) { sh_err("mkdir: %s: %s\n", argv[i], fs_strerror(e)); rc = 1; }
        }
    }
    if (!any) USAGE("mkdir [-p] <dir...>");
    return rc;
}

static int c_rm(int argc, char **argv) {
    int rec = 0, force = 0, rc = 0, any = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            for (char *f = argv[i] + 1; *f; f++) { if (*f == 'r' || *f == 'R') rec = 1; if (*f == 'f') force = 1; }
            continue;
        }
        any = 1;
        char p[FS_PATH];
        if (resolve_or_err("rm", argv[i], p)) { rc = 1; continue; }
        if (!strcmp(p, "/") || !strcmp(p, sh_cwd) || !strncmp(sh_cwd, p, strlen(p)) ) {
            if (fs_stat(p) == FS_DIR && (!strcmp(p, "/") || (sh_cwd[strlen(p)] == '/' || !sh_cwd[strlen(p)]))) {
                sh_err("rm: refusing to remove '%s' (you are inside it)\n", argv[i]); rc = 1; continue;
            }
        }
        if (fs_stat(p) == FS_DIR && !rec) { sh_err("rm: %s: is a directory (use rm -r)\n", argv[i]); rc = 1; continue; }
        int e = fs_remove(p, rec);
        if (e && !(force && e == FS_ENOENT)) { sh_err("rm: %s: %s\n", argv[i], fs_strerror(e)); rc = 1; }
    }
    if (!any) USAGE("rm [-r] [-f] <path...>");
    return rc;
}

static int c_rmdir(int argc, char **argv) {
    if (argc < 2) USAGE("rmdir <dir...>");
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_err("rmdir", argv[i], p)) { rc = 1; continue; }
        if (fs_stat(p) != FS_DIR) { sh_err("rmdir: %s: not a directory\n", argv[i]); rc = 1; continue; }
        int e = fs_remove(p, 0);
        if (e) { sh_err("rmdir: %s: %s\n", argv[i], fs_strerror(e)); rc = 1; }
    }
    return rc;
}

static int c_touch(int argc, char **argv) {
    if (argc < 2) USAGE("touch <file...>");
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_err("touch", argv[i], p)) { rc = 1; continue; }
        if (fs_stat(p) == FS_NONE) {
            int e = fs_write(p, "", 0, 0);
            if (e) { sh_err("touch: %s: %s\n", argv[i], fs_strerror(e)); rc = 1; }
        }
    }
    return rc;
}

static int c_cat(int argc, char **argv) {
    int num = 0, first = 1;
    if (argc > 1 && !strcmp(argv[1], "-n")) { num = 1; first = 2; }
    if (first >= argc && !sh_in) USAGE("cat [-n] <file...>   (or pipe into it)");
    size_t len;
    char *b = sh_slurp(argc, argv, first, &len, "cat");
    if (!b) return 1;
    if (!num) {
        sh_write(b, len);
        if (len && b[len - 1] != '\n' && sh_tty()) sh_putc('\n');
    } else {
        char **ls; int n = sh_lines(b, len, &ls);
        for (int i = 0; i < n; i++) { sh_cprintf(DGRAY, "%6d  ", i + 1); sh_printf("%s\n", ls[i]); }
        kfree(ls);
    }
    kfree(b);
    return 0;
}

static int do_write(int argc, char **argv, int append) {
    if (argc < 2) { sh_err("usage: %s <file> <text...>\n", argv[0]); return 2; }
    char p[FS_PATH];
    if (resolve_or_err(argv[0], argv[1], p)) return 1;
    char *t = join_args(argc, argv, 2);
    size_t l = strlen(t);
    t = krealloc(t, l + 2);
    t[l] = '\n'; t[l + 1] = 0;
    int e = fs_write(p, t, l + 1, append);
    kfree(t);
    if (e) { sh_err("%s: %s: %s\n", argv[0], argv[1], fs_strerror(e)); return 1; }
    return 0;
}
static int c_write(int argc, char **argv)  { return do_write(argc, argv, 0); }
static int c_append(int argc, char **argv) { return do_write(argc, argv, 1); }

static int c_edit(int argc, char **argv) {
    if (argc < 2) USAGE("edit <file>");
    if (!sh_tty()) { sh_err("edit: needs the screen (don't pipe it)\n"); return 1; }
    char p[FS_PATH];
    if (resolve_or_err("edit", argv[1], p)) return 1;
    if (fs_stat(p) == FS_DIR) { sh_err("edit: %s: is a directory\n", argv[1]); return 1; }
    return kedit(p);
}

static int copy_or_move(int argc, char **argv, int move) {
    const char *who = argv[0];
    if (argc != 3) { sh_err("usage: %s <source> <dest>\n", who); return 2; }
    char src[FS_PATH], dst[FS_PATH];
    if (resolve_or_err(who, argv[1], src) || resolve_or_err(who, argv[2], dst)) return 1;
    int st = fs_stat(src);
    if (st == FS_NONE) { sh_err("%s: %s: no such file or directory\n", who, argv[1]); return 1; }
    if (fs_stat(dst) == FS_DIR) { char t[FS_PATH]; join(t, dst, basename(src)); strncpy(dst, t, FS_PATH); }
    if (!strcmp(src, dst)) { sh_err("%s: source and destination are the same\n", who); return 1; }
    int e;
    if (move) e = fs_rename(src, dst);
    else {
        if (st == FS_DIR) { sh_err("cp: %s: is a directory (cp copies files)\n", argv[1]); return 1; }
        size_t l; const char *d = fs_read(src, &l);
        char *copy = kmalloc(l + 1); memcpy(copy, d, l);
        e = fs_write(dst, copy, l, 0);
        kfree(copy);
    }
    if (e) { sh_err("%s: %s: %s\n", who, argv[2], fs_strerror(e)); return 1; }
    return 0;
}
static int c_cp(int argc, char **argv) { return copy_or_move(argc, argv, 0); }
static int c_mv(int argc, char **argv) { return copy_or_move(argc, argv, 1); }

/* ================= text tools ================= */

static int c_echo(int argc, char **argv) {
    int nl = 1, first = 1;
    if (argc > 1 && !strcmp(argv[1], "-n")) { nl = 0; first = 2; }
    for (int i = first; i < argc; i++) { sh_puts(argv[i]); if (i < argc - 1) sh_putc(' '); }
    if (nl) sh_putc('\n');
    return 0;
}

static int c_grep(int argc, char **argv) {
    int icase = 0, inv = 0, num = 0, cnt = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (char *f = argv[i] + 1; *f; f++) switch (*f) {
            case 'i': icase = 1; break;
            case 'v': inv = 1; break;
            case 'n': num = 1; break;
            case 'c': cnt = 1; break;
            default: sh_err("grep: unknown option -%c\n", *f); return 2;
        }
    if (i >= argc) USAGE("grep [-i] [-v] [-n] [-c] <text> [file...]");
    const char *pat = argv[i++];
    size_t len, pl = strlen(pat);
    char *b = sh_slurp(argc, argv, i, &len, "grep");
    if (!b) return 2;
    char **ls; int n = sh_lines(b, len, &ls), hits = 0;
    for (int k = 0; k < n; k++) {
        const char *m = kstrstr(ls[k], pat, icase);
        if (inv ? m != NULL : m == NULL) continue;
        hits++;
        if (cnt) continue;
        if (num) sh_cprintf(LGREEN, "%d:", k + 1);
        if (!inv && pl && sh_tty()) {
            const char *s = ls[k];
            while ((m = kstrstr(s, pat, icase))) {
                sh_write(s, m - s);
                char hl[LINE]; size_t hlen = pl < LINE - 1 ? pl : LINE - 1;
                memcpy(hl, m, hlen); hl[hlen] = 0;
                sh_cprintf(LRED, "%s", hl);
                s = m + pl;
            }
            sh_puts(s);
        } else sh_puts(ls[k]);
        sh_putc('\n');
    }
    if (cnt) sh_printf("%d\n", hits);
    kfree(ls); kfree(b);
    return hits ? 0 : 1;
}

static int c_wc(int argc, char **argv) {
    int fl = 0, fw = 0, fc = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (char *f = argv[i] + 1; *f; f++) { if (*f == 'l') fl = 1; if (*f == 'w') fw = 1; if (*f == 'c') fc = 1; }
    if (!fl && !fw && !fc) fl = fw = fc = 1;
    size_t len;
    char *b = sh_slurp(argc, argv, i, &len, "wc");
    if (!b) return 1;
    u32 lines = 0, words = 0; int inw = 0;
    for (size_t k = 0; k < len; k++) {
        if (b[k] == '\n') lines++;
        int sp = b[k] == ' ' || b[k] == '\n' || b[k] == '\t';
        if (!sp && !inw) words++;
        inw = !sp;
    }
    if (fl) sh_printf("%7u", lines);
    if (fw) sh_printf("%7u", words);
    if (fc) sh_printf("%7u", len);
    sh_putc('\n');
    kfree(b);
    return 0;
}

static int head_tail(int argc, char **argv, int tail) {
    int n = 10;
    int i = count_opt(argc, argv, &n);
    size_t len;
    char *b = sh_slurp(argc, argv, i, &len, argv[0]);
    if (!b) return 1;
    char **ls; int cnt = sh_lines(b, len, &ls);
    int start = tail ? (cnt > n ? cnt - n : 0) : 0, end = tail ? cnt : (n < cnt ? n : cnt);
    for (int k = start; k < end; k++) sh_printf("%s\n", ls[k]);
    kfree(ls); kfree(b);
    return 0;
}
static int c_head(int argc, char **argv) { return head_tail(argc, argv, 0); }
static int c_tail(int argc, char **argv) { return head_tail(argc, argv, 1); }

static int numcmp(const char *a, const char *b) { int x = atoi(a), y = atoi(b); return x < y ? -1 : x > y; }

static int c_sort(int argc, char **argv) {
    int rev = 0, num = 0, uniq = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (char *f = argv[i] + 1; *f; f++) { if (*f == 'r') rev = 1; if (*f == 'n') num = 1; if (*f == 'u') uniq = 1; }
    size_t len;
    char *b = sh_slurp(argc, argv, i, &len, "sort");
    if (!b) return 1;
    char **ls; int n = sh_lines(b, len, &ls);
    for (int k = 1; k < n; k++) {
        char *key = ls[k]; int j = k - 1;
        while (j >= 0) {
            int c = num ? numcmp(ls[j], key) : strcmp(ls[j], key);
            if (rev ? c >= 0 : c <= 0) break;
            ls[j + 1] = ls[j]; j--;
        }
        ls[j + 1] = key;
    }
    for (int k = 0; k < n; k++) if (!uniq || !k || strcmp(ls[k], ls[k - 1])) sh_printf("%s\n", ls[k]);
    kfree(ls); kfree(b);
    return 0;
}

static int c_uniq(int argc, char **argv) {
    int count = 0, i = 1;
    if (argc > 1 && !strcmp(argv[1], "-c")) { count = 1; i = 2; }
    size_t len;
    char *b = sh_slurp(argc, argv, i, &len, "uniq");
    if (!b) return 1;
    char **ls; int n = sh_lines(b, len, &ls);
    for (int k = 0; k < n; ) {
        int j = k;
        while (j < n && !strcmp(ls[j], ls[k])) j++;
        if (count) sh_printf("%7d %s\n", j - k, ls[k]); else sh_printf("%s\n", ls[k]);
        k = j;
    }
    kfree(ls); kfree(b);
    return 0;
}

static int transform(int argc, char **argv, int mode) {
    size_t len;
    char *b = sh_slurp(argc, argv, 1, &len, argv[0]);
    if (!b) return 1;
    char **ls; int n = sh_lines(b, len, &ls);
    for (int k = 0; k < n; k++) {
        char *s = ls[k]; size_t l = strlen(s);
        if (mode == 0) for (size_t a = 0, z = l ? l - 1 : 0; a < z; a++, z--) { char t = s[a]; s[a] = s[z]; s[z] = t; }
        else for (size_t a = 0; a < l; a++) s[a] = mode == 1 ? toupper(s[a]) : tolower(s[a]);
        sh_printf("%s\n", s);
    }
    kfree(ls); kfree(b);
    return 0;
}
static int c_rev(int argc, char **argv)   { return transform(argc, argv, 0); }
static int c_upper(int argc, char **argv) { return transform(argc, argv, 1); }
static int c_lower(int argc, char **argv) { return transform(argc, argv, 2); }

static int c_seq(int argc, char **argv) {
    int first = 1, step = 1, last;
    if (argc == 2) last = atoi(argv[1]);
    else if (argc == 3) { first = atoi(argv[1]); last = atoi(argv[2]); }
    else if (argc == 4) { first = atoi(argv[1]); step = atoi(argv[2]); last = atoi(argv[3]); }
    else USAGE("seq [first [step]] last");
    if (!step) { sh_err("seq: step can't be 0\n"); return 1; }
    int count = 0;
    for (int v = first; step > 0 ? v <= last : v >= last; v += step) {
        sh_printf("%d\n", v);
        if (++count % 200 == 0 && sh_interrupted()) return 130;
        if (count >= 100000) break;
    }
    return 0;
}

static int c_hexdump(int argc, char **argv) {
    size_t len;
    char *b = sh_slurp(argc, argv, 1, &len, "hexdump");
    if (!b) return 1;
    for (size_t o = 0; o < len; o += 16) {
        sh_cprintf(DGRAY, "%08x  ", o);
        for (int k = 0; k < 16; k++) {
            if (o + k < len) sh_printf("%02x ", (u8)b[o + k]); else sh_puts("   ");
            if (k == 7) sh_putc(' ');
        }
        sh_cprintf(LCYAN, " |");
        for (int k = 0; k < 16 && o + k < len; k++) { char c = b[o + k]; sh_putc(c >= 32 && c < 127 ? c : '.'); }
        sh_cprintf(LCYAN, "|\n");
        if ((o / 16) % 64 == 63 && sh_interrupted()) break;
    }
    kfree(b);
    return 0;
}

static int c_tee(int argc, char **argv) {
    int append = 0, i = 1;
    if (argc > 1 && !strcmp(argv[1], "-a")) { append = 1; i = 2; }
    if (!sh_in) { sh_err("tee: pipe something into it\n"); return 1; }
    for (; i < argc; i++) {
        char p[FS_PATH];
        if (resolve_or_err("tee", argv[i], p)) return 1;
        int e = fs_write(p, sh_in, sh_inlen, append);
        if (e) { sh_err("tee: %s: %s\n", argv[i], fs_strerror(e)); return 1; }
    }
    sh_write(sh_in, sh_inlen);
    return 0;
}

static int c_yes(int argc, char **argv) {
    const char *s = argc > 1 ? argv[1] : "y";
    int limit = sh_tty() ? 1000000 : 1000;
    for (int i = 0; i < limit; i++) {
        sh_printf("%s\n", s);
        if (i % 50 == 0 && sh_interrupted()) return 130;
    }
    return 0;
}

/* ================= shell features ================= */

static int c_env(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *n, *v;
    for (int i = 0; i < 48; i++) if (env_iter(i, &n, &v)) { sh_cprintf(LCYAN, "%s", n); sh_printf("=%s\n", v); }
    sh_cprintf(DGRAY, "PWD=%s  THEME=%s  (plus $RANDOM $UPTIME $?)\n", sh_cwd, sh_theme->name);
    return 0;
}

static int c_export(int argc, char **argv) {
    if (argc < 2) return c_env(argc, argv);
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i]) { sh_err("%s: expected NAME=value, got '%s'\n", argv[0], argv[i]); rc = 1; continue; }
        *eq = 0;
        if (env_set(argv[i], eq + 1)) { sh_err("%s: can't set %s\n", argv[0], argv[i]); rc = 1; }
        *eq = '=';
    }
    return rc;
}

static int c_unset(int argc, char **argv) {
    if (argc < 2) USAGE("unset <NAME...>");
    for (int i = 1; i < argc; i++) env_unset(argv[i]);
    return 0;
}

static int c_alias(int argc, char **argv) {
    const char *n, *v;
    if (argc < 2) {
        for (int i = 0; i < 48; i++) if (alias_iter(i, &n, &v)) { sh_cprintf(LCYAN, "alias %s", n); sh_printf("='%s'\n", v); }
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq) {
            const char *a = alias_get(argv[i]);
            if (a) sh_printf("alias %s='%s'\n", argv[i], a); else { sh_err("alias: %s: not found\n", argv[i]); rc = 1; }
            continue;
        }
        *eq = 0;
        if (alias_set(argv[i], eq + 1)) { sh_err("alias: can't set %s\n", argv[i]); rc = 1; }
        *eq = '=';
    }
    return rc;
}

static int c_unalias(int argc, char **argv) {
    if (argc < 2) USAGE("unalias <name...>");
    int rc = 0;
    for (int i = 1; i < argc; i++) if (alias_unset(argv[i])) { sh_err("unalias: %s: not found\n", argv[i]); rc = 1; }
    return rc;
}

static int c_history(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-c")) { hist_clear(); return 0; }
    for (int i = hist_first(); i < hist_count(); i++) { sh_cprintf(DGRAY, "%5d  ", i + 1); sh_printf("%s\n", hist_get(i)); }
    return 0;
}

static int c_type(int argc, char **argv) {
    if (argc < 2) USAGE("type <name...>");
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = alias_get(argv[i]);
        char p[FS_PATH];
        if (a) sh_printf("%s is an alias for '%s'\n", argv[i], a);
        else if (sh_find_cmd(argv[i])) sh_printf("%s is a shell command\n", argv[i]);
        else if (!sh_resolve(argv[i], p) && fs_stat(p) == FS_FILE) sh_printf("%s is a script at %s\n", argv[i], p);
        else { sh_err("type: %s: not found\n", argv[i]); rc = 1; }
    }
    return rc;
}

static int c_source(int argc, char **argv) {
    if (argc < 2) USAGE("source <script>");
    char p[FS_PATH];
    if (resolve_or_err(argv[0], argv[1], p)) return 1;
    if (fs_stat(p) != FS_FILE) { sh_err("%s: %s: no such file\n", argv[0], argv[1]); return 1; }
    return sh_run_script(p, 1);
}

static int c_true(int argc, char **argv)  { (void)argc; (void)argv; return 0; }
static int c_false(int argc, char **argv) { (void)argc; (void)argv; return 1; }
static int c_exit(int argc, char **argv) {
    (void)argc; (void)argv;
    sh_printf("there is nowhere to exit to - you ARE the operating system.\n");
    sh_cprintf(DGRAY, "(use 'halt' to power off or 'reboot' to restart)\n");
    return 0;
}

static int c_sleep(int argc, char **argv) {
    if (argc < 2) USAGE("sleep <seconds> | sleep <n>ms");
    size_t l = strlen(argv[1]);
    u32 ms = (l > 2 && !strcmp(argv[1] + l - 2, "ms")) ? (u32)atoi(argv[1]) : (u32)atoi(argv[1]) * 1000;
    u32 end = timer_ticks() + ms * HZ / 1000;
    while (timer_ticks() < end) {
        if (sh_interrupted()) return 130;
        sleep_ms(10);
    }
    return 0;
}

static int c_time(int argc, char **argv) {
    if (argc < 2) USAGE("time <command...>");
    char *line = join_args(argc, argv, 1);
    u32 t0 = timer_ticks();
    int rc = sh_run_line(line, 1);
    u32 ms = (timer_ticks() - t0) * (1000 / HZ);
    kfree(line);
    cprintf(YELLOW, "\nreal  %u.%03us", ms / 1000, ms % 1000);
    cprintf(DGRAY, "   (exit %d)\n", rc);
    return rc;
}

static int c_watch(int argc, char **argv) {
    int secs = 2, i = 1;
    if (argc > 2 && !strcmp(argv[1], "-n")) { secs = atoi(argv[2]); i = 3; if (secs < 1) secs = 1; }
    if (i >= argc) USAGE("watch [-n seconds] <command...>");
    if (!sh_tty()) { sh_err("watch: needs the screen\n"); return 1; }
    char *line = join_args(argc, argv, i);
    int rc = 0;
    for (;;) {
        vga_clear();
        int y, mo, d, h, mi, s;
        rtc_read(&y, &mo, &d, &h, &mi, &s);
        cprintf(YELLOW, "Every %ds: %s", secs, line);
        cprintf(DGRAY, "   %02d:%02d:%02d   [any key stops]\n\n", h, mi, s);
        rc = sh_run_line(line, 1);
        u32 end = timer_ticks() + secs * HZ;
        int key = -1;
        while (timer_ticks() < end && (key = kbd_trygetc()) < 0) { sh_status_draw(); sleep_ms(50); }
        if (key >= 0) break;
    }
    kfree(line);
    return rc;
}

/* ================= calculator ================= */

static const char *cp;
static int cerr;
static int c_expr(void);
static void c_ws(void) { while (*cp == ' ') cp++; }
static int c_atom(void) {
    c_ws();
    if (*cp == '(') { cp++; int v = c_expr(); c_ws(); if (*cp == ')') cp++; else cerr = 1; return v; }
    if (*cp == '-') { cp++; return -c_atom(); }
    if (*cp == '+') { cp++; return c_atom(); }
    if (*cp == '~') { cp++; return ~c_atom(); }
    if (cp[0] == '0' && (cp[1] == 'x' || cp[1] == 'X')) {
        cp += 2; int v = 0, any = 0;
        for (;; cp++, any = 1) {
            int c = tolower(*cp);
            if (isdigit(c)) v = v * 16 + c - '0';
            else if (c >= 'a' && c <= 'f') v = v * 16 + c - 'a' + 10;
            else break;
        }
        if (!any) cerr = 1;
        return v;
    }
    if (isdigit(*cp)) { int v = 0; while (isdigit(*cp)) v = v * 10 + (*cp++ - '0'); return v; }
    cerr = 1;
    return 0;
}
static int c_pow(void) {
    int b = c_atom(); c_ws();
    if (cp[0] == '*' && cp[1] == '*') { cp += 2; int e = c_pow(), r = 1; while (e-- > 0) r *= b; return r; }
    return b;
}
static int c_term(void) {
    int v = c_pow();
    for (;;) {
        c_ws();
        char o = *cp;
        if ((o == '*' && cp[1] != '*') || o == '/' || o == '%') {
            cp++;
            int r = c_pow();
            if (o != '*' && !r) { cerr = 2; return 0; }
            v = o == '*' ? v * r : o == '/' ? v / r : v % r;
        } else return v;
    }
}
static int c_sum(void) {
    int v = c_term();
    for (;;) {
        c_ws();
        if (*cp == '+') { cp++; v += c_term(); }
        else if (*cp == '-') { cp++; v -= c_term(); }
        else return v;
    }
}
static int c_expr(void) {
    int v = c_sum();
    for (;;) {
        c_ws();
        if (*cp == '&' && cp[1] != '&') { cp++; v &= c_sum(); }
        else if (*cp == '^') { cp++; v ^= c_sum(); }
        else return v;
    }
}

static int c_calc(int argc, char **argv) {
    if (argc < 2) USAGE("calc <expression>   e.g. calc (3 + 4) * 2 ** 3");
    char *s = join_args(argc, argv, 1);
    cp = s; cerr = 0;
    int v = c_expr();
    c_ws();
    if (*cp && !cerr) cerr = 1;
    int rc = 0;
    if (cerr == 2) { sh_err("calc: the krill refuses to divide by zero\n"); rc = 1; }
    else if (cerr) { sh_err("calc: can't parse '%s'\n", s); rc = 1; }
    else {
        sh_printf("%d\n", v);
        if (sh_tty() && (v > 9 || v < 0)) sh_cprintf(DGRAY, "  hex 0x%x\n", v);
    }
    kfree(s);
    return rc;
}

/* ================= look & feel ================= */

static const char *color_names[16] = { "black","blue","green","cyan","red","magenta","brown","gray",
    "darkgray","lightblue","lightgreen","lightcyan","lightred","pink","yellow","white" };

static int color_id(const char *s) {
    if (isdigit(s[0])) { int v = atoi(s); return v >= 0 && v < 16 ? v : -1; }
    for (int i = 0; i < 16; i++) if (!strcmp(s, color_names[i])) return i;
    return -1;
}

static int c_colors(int argc, char **argv) {
    (void)argc; (void)argv;
    for (int i = 0; i < 16; i++) {
        u8 old = vga_getcolor();
        vga_setcolor(i < 8 ? WHITE : BLACK, i);
        kprintf(" %2d ", i);
        vga_setcolor(old & 15, old >> 4);
        cprintf(i, " %-10s", color_names[i]);
        if (i % 4 == 3) vga_putc('\n');
    }
    return 0;
}

static int c_color(int argc, char **argv) {
    if (argc < 2) { sh_err("usage: color <fg> [bg]\n"); return c_colors(argc, argv); }
    int fg = color_id(argv[1]), bg = argc > 2 ? color_id(argv[2]) : (vga_getcolor() >> 4);
    if (fg < 0 || bg < 0) { sh_err("color: unknown color (try 'colors')\n"); return 1; }
    vga_setcolor(fg, bg);
    return 0;
}

static int c_theme(int argc, char **argv) {
    if (argc < 2) {
        for (int i = 0; i < sh_nthemes; i++) {
            const struct theme *t = &sh_themes[i];
            u8 old = vga_getcolor();
            vga_setcolor(t->acc_fg, t->acc_bg); kprintf(" %-6s", t->name);
            vga_setcolor(t->bar_fg, t->bar_bg); kprintf(" bar ");
            vga_setcolor(t->user, t->bg); kprintf(" krill");
            vga_setcolor(t->fg, t->bg); kprintf(":");
            vga_setcolor(t->path, t->bg); kprintf("~");
            vga_setcolor(t->fg, t->bg); kprintf("$ text ");
            vga_setcolor(old & 15, old >> 4);
            kprintf("%s\n", t == sh_theme ? "  <- current" : "");
        }
        sh_cprintf(DGRAY, "usage: theme <name>\n");
        return 0;
    }
    for (int i = 0; i < sh_nthemes; i++)
        if (!strcmp(argv[1], sh_themes[i].name)) { sh_apply_theme(&sh_themes[i]); return 0; }
    sh_err("theme: no theme '%s' (run 'theme' to list)\n", argv[1]);
    return 1;
}

static int c_clear(int argc, char **argv) { (void)argc; (void)argv; if (sh_tty()) vga_clear(); return 0; }

static int c_fetch(int argc, char **argv) {
    (void)argc; (void)argv;
    u32 s = timer_ticks() / HZ;
    char info[10][64];
    const char *keys[10] = { "", "os", "kernel", "shell", "theme", "uptime", "memory", "storage", "display", "" };
    strncpy(info[0], "krill@reef", 64);
    strncpy(info[1], "Krill " KRILL_VERSION " (i386, multiboot)", 64);
    strncpy(info[2], "krillkern - ring 0, 100 Hz", 64);
    ksnprintf(info[3], 64, "ksh, %d commands", sh_ncmds);
    strncpy(info[4], sh_theme->name, 64);
    ksnprintf(info[5], 64, "%uh %um %us", s / 3600, (s / 60) % 60, s % 60);
    ksnprintf(info[6], 64, "%uK heap / %u MiB ram", (heap_used() + 1023) / 1024, mem_kb / 1024);
    ksnprintf(info[7], 64, "krillfs, %d nodes, %u bytes", fs_count(), fs_bytes());
    strncpy(info[8], "VGA text 80x25, 16 colors", 64);
    sh_putc('\n');
    for (int i = 0; i < 9; i++) {
        if (i < 4) sh_cprintf(i == 1 ? PINK : LRED, "%-24s", krill_art[i]);
        else sh_printf("%24s", "");
        if (i == 0) sh_cprintf(YELLOW, "  %s\n", info[0]);
        else { sh_cprintf(LCYAN, "  %-8s", keys[i]); sh_printf("%s\n", info[i]); }
    }
    if (sh_tty()) {
        kprintf("%24s  ", "");
        u8 old = vga_getcolor();
        for (int c = 0; c < 16; c++) { vga_setcolor(c, c); kprintf("  "); }
        vga_setcolor(old & 15, old >> 4);
        kprintf("\n");
    }
    sh_putc('\n');
    return 0;
}

static int c_swim(int argc, char **argv) {
    (void)argc; (void)argv;
    if (!sh_tty()) { sh_err("swim: needs the screen\n"); return 1; }
    sh_fullscreen(1);
    u8 sea = ATTR(LCYAN, BLUE);
    vga_cursor_show(0);
    int bub[14][2];
    for (int i = 0; i < 14; i++) { bub[i][0] = krand() % VGA_W; bub[i][1] = krand() % VGA_H; }
    int x = -24, y = 10, frame = 0;
    while (kbd_trygetc() < 0) {
        for (int yy = 0; yy < VGA_H; yy++)
            for (int xx = 0; xx < VGA_W; xx++)
                vga_putat(xx, yy, yy == 0 ? '~' : ' ', yy == 0 ? ATTR(WHITE, LBLUE) : sea);
        for (int i = 0; i < 14; i++) {
            vga_putat(bub[i][0], bub[i][1], (i & 1) ? 'o' : '.', ATTR(WHITE, BLUE));
            if (frame % 2 == 0 && --bub[i][1] < 1) { bub[i][1] = VGA_H - 1; bub[i][0] = krand() % VGA_W; }
        }
        for (int xx = 0; xx < VGA_W; xx++)
            vga_putat(xx, VGA_H - 1, (xx * 7 + 3) % 5 ? '_' : 'w', ATTR(xx % 3 ? BROWN : LGREEN, BLUE));
        int bob = (frame / 4) % 2;
        for (int r = 0; r < 4; r++)
            for (int c = 0; krill_art[r][c]; c++)
                if (krill_art[r][c] != ' ')
                    vga_putat(x + c, y + r + bob, (r == 3 && (frame / 2) % 2) ? "\\\\/|"[c % 4] : krill_art[r][c],
                              ATTR(r == 1 && krill_art[r][c] == 'o' ? WHITE : (r == 3 ? PINK : LRED), BLUE));
        vga_strat(27, VGA_H - 2, " press any key to surface ", ATTR(LGRAY, BLUE));
        if (++x > VGA_W) { x = -24; y = 3 + krand() % 15; }
        frame++;
        sleep_ms(60);
    }
    sh_fullscreen(0);
    sh_apply_theme(sh_theme);
    vga_cursor_show(1);
    return 0;
}

static int c_fact(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *d = fs_read("/reef/facts.txt", NULL);
    if (!d || !*d) { sh_printf("no facts left. the whale ate them.\n"); return 1; }
    int lines = 0;
    for (const char *p = d; *p; p++) lines += *p == '\n';
    if (!lines) lines = 1;
    int pick = krand() % lines;
    while (pick-- && strchr(d, '\n')) d = strchr(d, '\n') + 1;
    sh_puts("  ");
    const char *e = strchr(d, '\n');
    if (e) { char t[LINE]; size_t l = e - d < LINE - 1 ? (size_t)(e - d) : LINE - 1; memcpy(t, d, l); t[l] = 0; sh_cprintf(LCYAN, "%s\n", t); }
    else sh_cprintf(LCYAN, "%s\n", d);
    return 0;
}

static int c_krillsay(int argc, char **argv) {
    char *t;
    if (argc > 1) t = join_args(argc, argv, 1);
    else if (sh_in) {
        t = kmalloc(sh_inlen + 1); memcpy(t, sh_in, sh_inlen); t[sh_inlen] = 0;
        for (char *p = t; *p; p++) if (*p == '\n') *p = ' ';
        size_t l = strlen(t);
        while (l && t[l - 1] == ' ') t[--l] = 0;
    } else t = kstrdup("blub.");
    size_t l = strlen(t);
    if (l > 70) { t[67] = t[68] = t[69] = '.'; t[70] = 0; l = 70; }
    sh_putc(' '); for (size_t i = 0; i < l + 2; i++) sh_putc('_'); sh_putc('\n');
    sh_printf("< %s >\n", t);
    sh_putc(' '); for (size_t i = 0; i < l + 2; i++) sh_putc('-'); sh_putc('\n');
    sh_printf("     \\\n      \\\n");
    for (int r = 0; r < 4; r++) { sh_printf("   "); sh_cprintf(r == 1 ? PINK : LRED, "%s\n", krill_art[r]); }
    kfree(t);
    return 0;
}

/* ================= greg ================= */

/* Easter egg: Greg, a baby lobster. Not in 'help' or Tab completion; you have
   to know his name. Colors come from the characters: eyes white, the striped
   tail and his little mouth pink, the rest lobster red. */
static const char *greg_art[] = {
    "       \\         /",
    "        \\       /",
    "  (\\/)   \\(o o)/   (\\/)",
    "   \\ \\___/  w  \\___/ /",
    "     \\___       ___/",
    "        |=======|",
    "        \\=======/",
    "         |=====|",
    "         \\=====/",
    "          |===|",
    "         _/\\_/\\_",
    "        (_/ V \\_)",
};

static u8 greg_color(char c) {
    if (c == 'o') return WHITE;
    if (c == '=' || c == 'w') return PINK;
    return LRED;
}

static const char *greg_says[] = {
    "hi! i'm greg. i'm a lobster. a small one.",
    "blub blub. that means hello in lobster.",
    "one day these claws will be HUGE.",
    "the krill and i are best friends. we swim to /reef together.",
    "don't tell anyone i'm here. i'm a secret.",
    "*snip snip*",
    "i'm only 3 inches long but i have big dreams.",
    "did you know lobsters can live to 100? i'm 2.",
};

static int c_greg(int argc, char **argv) {
    (void)argc; (void)argv;
    sh_putc('\n');
    for (unsigned r = 0; r < sizeof greg_art / sizeof *greg_art; r++) {
        sh_puts("  ");
        for (const char *p = greg_art[r]; *p; p++) {
            if (*p == ' ') sh_putc(' ');
            else sh_cprintf(greg_color(*p), "%c", *p);
        }
        sh_putc('\n');
    }
    sh_putc('\n');
    sh_cprintf(YELLOW, "  greg: ");
    sh_printf("%s\n", greg_says[krand() % (sizeof greg_says / sizeof *greg_says)]);
    return 0;
}

/* hidden commands: they run, but 'help' and Tab completion don't list them */
int sh_hidden_cmd(int argc, char **argv) {
    char name[8];
    int i = 0;
    for (; argv[0][i] && i < 7; i++) name[i] = (char)tolower(argv[0][i]);
    name[i] = 0;
    if (!argv[0][i] && !strcmp(name, "greg")) return c_greg(argc, argv);
    return -1;
}

/* ================= system ================= */

static int c_uptime(int argc, char **argv) {
    (void)argc; (void)argv;
    u32 s = timer_ticks() / HZ;
    sh_printf("up %u:%02u:%02u (%u ticks @ %u Hz)\n", s / 3600, (s / 60) % 60, s % 60, timer_ticks(), HZ);
    return 0;
}

static int c_date(int argc, char **argv) {
    (void)argc; (void)argv;
    static const char *mon[] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
    int y, mo, d, h, mi, s;
    rtc_read(&y, &mo, &d, &h, &mi, &s);
    sh_printf("%s %d %d  %02d:%02d:%02d\n", mon[(mo - 1) % 12], d, y, h, mi, s);
    return 0;
}

static int c_mem(int argc, char **argv) {
    (void)argc; (void)argv;
    size_t used = heap_used(), total = heap_total();
    int bar = used * 40 / total;
    sh_printf("ram    %u MiB\n", mem_kb / 1024);
    sh_printf("heap   %uK / %uK  [", (used + 1023) / 1024, total / 1024);
    for (int i = 0; i < 40; i++) sh_cprintf(i < bar ? LGREEN : DGRAY, "%c", i < bar ? '#' : '.');
    sh_printf("]\n");
    sh_printf("fs     %d / %d nodes, %u bytes of files\n", fs_count(), FS_MAX, fs_bytes());
    return 0;
}

static int c_reboot(int argc, char **argv) { (void)argc; (void)argv; power_reboot(); return 0; }
static int c_halt(int argc, char **argv)   { (void)argc; (void)argv; power_halt(); return 0; }

static int c_panic(int argc, char **argv) {
    (void)argc; (void)argv;
    volatile int z = 0;
    sh_printf("summoning a whale...\n");
    sleep_ms(500);
    sh_printf("%d", 1 / z);
    return 0;
}

static int c_help(int argc, char **argv);

int c_claude(int argc, char **argv);

const struct cmd sh_cmds[] = {
    /* files */
    { "ls",      "ls [-l] [path...]",            "list directory contents (-l for sizes)", c_ls },
    { "cd",      "cd [dir | -]",                 "change directory (no arg = home, - = previous)", c_cd },
    { "pwd",     "pwd",                          "print the current directory", c_pwd },
    { "tree",    "tree [dir]",                   "draw the directory tree", c_tree },
    { "cat",     "cat [-n] [file...]",           "print files or piped input (-n numbers lines)", c_cat },
    { "touch",   "touch <file...>",              "create empty files", c_touch },
    { "mkdir",   "mkdir [-p] <dir...>",          "make directories (-p makes parents too)", c_mkdir },
    { "rm",      "rm [-r] [-f] <path...>",       "remove files (-r for directories)", c_rm },
    { "rmdir",   "rmdir <dir...>",               "remove empty directories", c_rmdir },
    { "cp",      "cp <src> <dest>",              "copy a file", c_cp },
    { "mv",      "mv <src> <dest>",              "move or rename a file or directory", c_mv },
    { "write",   "write <file> <text...>",       "overwrite a file with a line of text", c_write },
    { "append",  "append <file> <text...>",      "append a line of text to a file", c_append },
    { "edit",    "edit <file>",                  "full-screen text editor", c_edit },
    /* text */
    { "echo",    "echo [-n] <text...>",          "print text", c_echo },
    { "grep",    "grep [-ivnc] <text> [file...]","find lines containing text", c_grep },
    { "wc",      "wc [-lwc] [file...]",          "count lines, words, bytes", c_wc },
    { "head",    "head [-n N] [file...]",        "first N lines (default 10)", c_head },
    { "tail",    "tail [-n N] [file...]",        "last N lines (default 10)", c_tail },
    { "sort",    "sort [-rnu] [file...]",        "sort lines (-r reverse, -n numeric, -u unique)", c_sort },
    { "uniq",    "uniq [-c] [file...]",          "collapse repeated lines (-c counts)", c_uniq },
    { "rev",     "rev [file...]",                "reverse each line", c_rev },
    { "upper",   "upper [file...]",              "convert to UPPERCASE", c_upper },
    { "lower",   "lower [file...]",              "convert to lowercase", c_lower },
    { "seq",     "seq [first [step]] last",      "print a sequence of numbers", c_seq },
    { "hexdump", "hexdump [file...]",            "hex + ascii dump", c_hexdump },
    { "tee",     "tee [-a] <file...>",           "copy piped input to files and the screen", c_tee },
    { "yes",     "yes [text]",                   "repeat text until Ctrl+C", c_yes },
    { "calc",    "calc <expression>",            "integer math: + - * / % ** & ^ ~ ( ) 0x..", c_calc },
    /* shell */
    { "help",    "help [command]",               "list commands, or show help for one", c_help },
    { "clear",   "clear",                        "clear the screen (Ctrl+L)", c_clear },
    { "history", "history [-c]",                 "show (or clear) command history", c_history },
    { "alias",   "alias [name='command']",       "list or define aliases", c_alias },
    { "unalias", "unalias <name...>",            "remove aliases", c_unalias },
    { "env",     "env",                          "list environment variables", c_env },
    { "export",  "export NAME=value...",         "set environment variables", c_export },
    { "set",     "set NAME=value...",            "same as export", c_export },
    { "unset",   "unset <NAME...>",              "remove environment variables", c_unset },
    { "type",    "type <name...>",               "tell what a name is (alias, command, script)", c_type },
    { "source",  "source <script>",              "run a script in this shell", c_source },
    { ".",       ". <script>",                   "same as source", c_source },
    { "sleep",   "sleep <secs> | sleep <n>ms",   "wait (Ctrl+C cancels)", c_sleep },
    { "time",    "time <command...>",            "run a command and time it", c_time },
    { "watch",   "watch [-n secs] <command...>", "re-run a command every few seconds", c_watch },
    { "true",    "true",                         "succeed", c_true },
    { "false",   "false",                        "fail", c_false },
    { "exit",    "exit",                         "try to leave", c_exit },
    /* look & feel */
    { "theme",   "theme [name]",                 "list or switch color themes", c_theme },
    { "color",   "color <fg> [bg]",              "set text color", c_color },
    { "colors",  "colors",                       "show the 16-color palette", c_colors },
    { "krillfetch", "krillfetch",                "system info, with style", c_fetch },
    { "neofetch","neofetch",                     "same as krillfetch", c_fetch },
    { "swim",    "swim",                         "watch the krill swim", c_swim },
    { "fact",    "fact",                         "a random krill fact", c_fact },
    { "krillsay","krillsay [text]",              "a krill says something", c_krillsay },
    /* system */
    { "uptime",  "uptime",                       "time since boot", c_uptime },
    { "date",    "date",                         "current date and time", c_date },
    { "mem",     "mem",                          "memory and storage usage", c_mem },
    { "reboot",  "reboot",                       "restart the machine", c_reboot },
    { "halt",    "halt",                         "power off", c_halt },
    { "panic",   "panic",                        "crash on purpose", c_panic },
    /* ai */
    { "claude",  "claude [-n] [question...] | claude login [key|subscription] | logout | status","Claude, in your terminal (no args: chat; -n: new chat; or type ? <question>)", c_claude },
};
const int sh_ncmds = sizeof sh_cmds / sizeof sh_cmds[0];

static int c_help(int argc, char **argv) {
    if (argc > 1) {
        const struct cmd *c = sh_find_cmd(argv[1]);
        if (!c) {
            const char *a = alias_get(argv[1]);
            if (a) { sh_printf("%s is an alias for '%s'\n", argv[1], a); return 0; }
            sh_err("help: no command '%s'\n", argv[1]);
            return 1;
        }
        sh_cprintf(YELLOW, "usage: %s\n", c->usage);
        sh_printf("  %s\n", c->help);
        return 0;
    }
    sh_cprintf(YELLOW, "ksh " KRILL_VERSION " - %d commands. 'help <command>' for details.\n", sh_ncmds);
    static const struct { int from; const char *title; } groups[] = {
        { 0, "files" }, { 14, "text" }, { 29, "shell" }, { 47, "look & feel" }, { 55, "system" }, { 61, "ai" }, { 62, NULL } };
    for (int g = 0; groups[g].title; g++) {
        sh_cprintf(DGRAY, "%-12s", groups[g].title);
        int col = 0;
        for (int i = groups[g].from; i < groups[g + 1].from && i < sh_ncmds; i++) {
            if (col == 6) { sh_printf("\n%-12s", ""); col = 0; }
            sh_cprintf(LCYAN, "%-11s", sh_cmds[i].name);
            col++;
        }
        sh_putc('\n');
    }
    sh_cprintf(YELLOW, "syntax ");
    sh_printf(" a | b   a > f   a >> f   a < f   a && b   a || b   a ; b   # note\n");
    sh_printf("        $VAR ${VAR} $? ~   'single' \"double $VAR\"   *.txt   NAME=val\n");
    sh_printf("        !! !12 !ec (history)   alias ll='ls -l'   ./script.ksh\n");
    sh_cprintf(YELLOW, "keys   ");
    sh_printf(" Tab complete  Up/Down history  Ctrl+R search  PgUp/PgDn scroll\n");
    sh_printf("        Ctrl+A/E home/end  Ctrl+U/K/W delete  Ctrl+L clear  Ctrl+C cancel\n");
    return 0;
}

void power_reboot(void) {
    kprintf("rebooting...\n");
    __asm__ volatile("cli");
    while (inb(0x64) & 2) ;
    outb(0x64, 0xFE);
    for (;;) __asm__ volatile("hlt");
}

void power_halt(void) {
    kprintf("the krill sinks into the deep. goodbye.\n");
    outw(0x604, 0x2000);    /* QEMU */
    outw(0xB004, 0x2000);   /* Bochs / old QEMU */
    outw(0x4004, 0x3400);   /* VirtualBox */
    __asm__ volatile("cli");
    kprintf("it is now safe to turn off your computer.\n");
    for (;;) __asm__ volatile("hlt");
}
