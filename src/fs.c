#include "krill.h"

/* krillfs: an in-memory tree. Every node stores its absolute path; "/" is implicit. */
struct node { char path[FS_PATH]; char *data; size_t size; u8 used, dir; };
static struct node nodes[FS_MAX];

const char *fs_strerror(int e) {
    switch (e) {
    case FS_ENOENT: return "no such file or directory";
    case FS_EEXIST: return "already exists";
    case FS_ENOTDIR: return "not a directory";
    case FS_EISDIR: return "is a directory";
    case FS_ENOTEMPTY: return "directory not empty";
    case FS_EFULL: return "filesystem full";
    case FS_ENAME: return "path too long";
    case FS_ENOMEM: return "out of memory";
    case FS_EINVAL: return "invalid argument";
    }
    return "error";
}

int fs_normalize(const char *cwd, const char *in, char *out) {
    char tmp[FS_PATH * 2];
    size_t n = 0;
    if (in[0] != '/') {
        size_t l = strlen(cwd);
        if (l >= sizeof tmp) return FS_ENAME;
        memcpy(tmp, cwd, l); n = l;
        tmp[n++] = '/';
    }
    size_t l = strlen(in);
    if (n + l + 1 >= sizeof tmp) return FS_ENAME;
    memcpy(tmp + n, in, l + 1);

    size_t o = 0;
    out[0] = 0;
    char *p = tmp;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char *s = p;
        while (*p && *p != '/') p++;
        size_t cl = p - s;
        if (cl == 1 && s[0] == '.') continue;
        if (cl == 2 && s[0] == '.' && s[1] == '.') {
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            out[o] = 0;
            continue;
        }
        if (o + cl + 2 >= FS_PATH) return FS_ENAME;
        out[o++] = '/';
        memcpy(out + o, s, cl);
        o += cl;
        out[o] = 0;
    }
    if (!o) { out[0] = '/'; out[1] = 0; }
    return FS_OK;
}

static struct node *find(const char *path) {
    for (int i = 0; i < FS_MAX; i++) if (nodes[i].used && !strcmp(nodes[i].path, path)) return &nodes[i];
    return NULL;
}

int fs_stat(const char *path) {
    if (!strcmp(path, "/")) return FS_DIR;
    struct node *n = find(path);
    return n ? n->dir : FS_NONE;
}

static int parent_ok(const char *path) {
    char par[FS_PATH];
    strncpy(par, path, FS_PATH);
    char *s = strrchr(par, '/');
    if (!s) return FS_EINVAL;
    if (s == par) s[1] = 0; else *s = 0;
    int t = fs_stat(par);
    if (t == FS_NONE) return FS_ENOENT;
    if (t != FS_DIR) return FS_ENOTDIR;
    return FS_OK;
}

static struct node *alloc_node(const char *path, int dir) {
    for (int i = 0; i < FS_MAX; i++) if (!nodes[i].used) {
        struct node *n = &nodes[i];
        memset(n, 0, sizeof *n);
        strncpy(n->path, path, FS_PATH);
        n->used = 1; n->dir = dir;
        return n;
    }
    return NULL;
}

int fs_mkdir(const char *path) {
    if (fs_stat(path) != FS_NONE) return FS_EEXIST;
    int e = parent_ok(path);
    if (e) return e;
    return alloc_node(path, 1) ? FS_OK : FS_EFULL;
}

int fs_write(const char *path, const char *data, size_t len, int append) {
    struct node *n = find(path);
    if (!strcmp(path, "/") || (n && n->dir)) return FS_EISDIR;
    if (!n) {
        int e = parent_ok(path);
        if (e) return e;
        if (!(n = alloc_node(path, 0))) return FS_EFULL;
    }
    size_t base = append ? n->size : 0;
    char *nd = kmalloc(base + len + 1);
    if (!nd) return FS_ENOMEM;
    if (base) memcpy(nd, n->data, base);
    memcpy(nd + base, data, len);
    nd[base + len] = 0;
    kfree(n->data);
    n->data = nd;
    n->size = base + len;
    return FS_OK;
}

const char *fs_read(const char *path, size_t *len) {
    struct node *n = find(path);
    if (!n || n->dir) return NULL;
    if (len) *len = n->size;
    return n->data ? n->data : "";
}

static int is_under(const char *path, const char *dir) {
    size_t l = strlen(dir);
    if (!strcmp(dir, "/")) return path[0] == '/' && path[1];
    return !strncmp(path, dir, l) && path[l] == '/';
}

int fs_remove(const char *path, int recursive) {
    if (!strcmp(path, "/")) return FS_EINVAL;
    struct node *n = find(path);
    if (!n) return FS_ENOENT;
    if (n->dir) {
        int has = 0;
        for (int i = 0; i < FS_MAX; i++) if (nodes[i].used && is_under(nodes[i].path, path)) has = 1;
        if (has && !recursive) return FS_ENOTEMPTY;
        for (int i = 0; i < FS_MAX; i++)
            if (nodes[i].used && is_under(nodes[i].path, path)) { kfree(nodes[i].data); memset(&nodes[i], 0, sizeof nodes[i]); }
    }
    kfree(n->data);
    memset(n, 0, sizeof *n);
    return FS_OK;
}

int fs_rename(const char *from, const char *to) {
    struct node *n = find(from);
    if (!n) return FS_ENOENT;
    if (fs_stat(to) != FS_NONE) return FS_EEXIST;
    if (is_under(to, from)) return FS_EINVAL;
    int e = parent_ok(to);
    if (e) return e;
    size_t fl = strlen(from), tl = strlen(to);
    for (int i = 0; i < FS_MAX; i++)
        if (nodes[i].used && is_under(nodes[i].path, from) && strlen(nodes[i].path) - fl + tl >= FS_PATH) return FS_ENAME;
    for (int i = 0; i < FS_MAX; i++)
        if (nodes[i].used && is_under(nodes[i].path, from)) {
            char np[FS_PATH];
            ksnprintf(np, sizeof np, "%s%s", to, nodes[i].path + fl);
            strncpy(nodes[i].path, np, FS_PATH);
        }
    strncpy(n->path, to, FS_PATH);
    return FS_OK;
}

int fs_next_child(const char *dir, int *it, const char **name, int *isdir, size_t *size) {
    size_t dl = strcmp(dir, "/") ? strlen(dir) : 0;
    for (; *it < FS_MAX; (*it)++) {
        struct node *n = &nodes[*it];
        if (!n->used || !is_under(n->path, dir)) continue;
        const char *rest = n->path + dl + 1;
        if (strchr(rest, '/')) continue;
        *name = rest; *isdir = n->dir; *size = n->size;
        (*it)++;
        return 1;
    }
    return 0;
}

int fs_count(void) { int c = 0; for (int i = 0; i < FS_MAX; i++) c += nodes[i].used; return c; }
size_t fs_bytes(void) { size_t b = 0; for (int i = 0; i < FS_MAX; i++) if (nodes[i].used) b += nodes[i].size; return b; }

static void seed(const char *p, const char *s) { fs_write(p, s, strlen(s), 0); }

void fs_init(void) {
    fs_mkdir("/reef");
    fs_mkdir("/reef/scripts");
    fs_mkdir("/etc");
    fs_mkdir("/tmp");
    seed("/reef/readme.txt",
        "Welcome to Krill " KRILL_VERSION "!\n"
        "Krill is a tiny 32-bit operating system that lives in the deep.\n"
        "Everything lives in RAM (krillfs), so it all vanishes on reboot.\n"
        "\n"
        "Try these:\n"
        "  help                      list every command\n"
        "  ls -l /                   look around\n"
        "  cat facts.txt | grep -i whale\n"
        "  sort -r facts.txt > sorted.txt && cat sorted.txt\n"
        "  echo $USER lives in $HOME\n"
        "  watch -n 1 date           live clock (any key stops)\n"
        "  edit notes.txt            full-screen editor\n"
        "  scripts/hello.ksh         run a script\n"
        "Keys: Tab completes, Up/Down history, Ctrl+R searches history,\n"
        "      PgUp/PgDn scroll back, Ctrl+C cancels, Ctrl+L clears.\n");
    seed("/reef/facts.txt",
        "Antarctic krill are about 6 cm long and weigh around 2 grams.\n"
        "All the Antarctic krill on Earth together outweigh all humans.\n"
        "Krill glow: they have light organs called photophores.\n"
        "A blue whale can eat around 4 tonnes of krill a day.\n"
        "Krill can shrink when food is scarce, and grow again later.\n"
        "Krill swarms can be so dense they turn the sea red or orange.\n"
        "Krill molt their shells and can flee a predator by leaving it behind.\n"
        "Krill live for up to 6 years in the Southern Ocean.\n");
    seed("/reef/scripts/hello.ksh",
        "# a krill shell script: run it with `scripts/hello.ksh` or `source`\n"
        "echo \"Hello from $SHELL on Krill $VERSION!\"\n"
        "echo \"You are $USER, standing in $PWD\"\n"
        "echo files here: ; ls\n"
        "calc 6 * 7 > /tmp/answer && echo the answer is saved in /tmp/answer\n");
    seed("/etc/motd", "The ocean is big. You are small. Swim anyway.\n");
    seed("/etc/krillrc",
        "# krill shell startup file - runs at boot\n"
        "export USER=krill HOME=/reef SHELL=ksh VERSION=" KRILL_VERSION " EDITOR=edit\n"
        "alias ll='ls -l'\n"
        "alias la='ls -l /'\n"
        "alias cls=clear\n"
        "alias ..='cd ..'\n"
        "alias fetch=krillfetch\n"
        "alias nano=edit\n"
        "alias man=help\n");
}
