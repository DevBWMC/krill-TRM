#pragma once
#include <stdarg.h>

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long long u64;
typedef unsigned int   size_t;
#define NULL ((void *)0)

#define KRILL_VERSION "0.2"

static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline u8   inb(u16 p)        { u8 r; __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(p)); return r; }
static inline void outw(u16 p, u16 v){ __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
static inline void io_wait(void)     { outb(0x80, 0); }

struct regs {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 int_no, err_code;
    u32 eip, cs, eflags, useresp, ss;
};

/* lib.c */
void  *memset(void *d, int c, size_t n);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strncpy(char *d, const char *s, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
const char *kstrstr(const char *h, const char *n, int icase);
int    tolower(int c);
int    toupper(int c);
int    atoi(const char *s);
int    isdigit(int c);
int    kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int    ksnprintf(char *buf, size_t n, const char *fmt, ...);
u32    krand(void);
void   ksrand(u32 seed);

/* vga.c */
enum { BLACK, BLUE, GREEN, CYAN, RED, MAGENTA, BROWN, LGRAY, DGRAY, LBLUE, LGREEN, LCYAN, LRED, PINK, YELLOW, WHITE };
#define VGA_W 80
#define VGA_H 25
#define ATTR(fg, bg) ((u8)(((bg) << 4) | (fg)))
void vga_init(void);
void vga_clear(void);              /* clears the scrolling region */
void vga_fill(u8 attr);            /* clears the whole screen */
void vga_setcolor(u8 fg, u8 bg);
u8   vga_getcolor(void);
void vga_putc(char c);
void vga_puts(const char *s);
void vga_putat(int x, int y, char c, u8 attr);
void vga_strat(int x, int y, const char *s, u8 attr);
void vga_cursor_show(int on);
void vga_get_pos(int *x, int *y);
void vga_set_pos(int x, int y);
void vga_set_top(int top);         /* first row of the scrolling region */
int  vga_get_top(void);
void vga_mute_serial(int m);
void vga_view_scroll(int delta);   /* scrollback: + is up */
void vga_view_reset(void);
int  vga_viewing(void);
void kprintf(const char *fmt, ...);
void cprintf(u8 fg, const char *fmt, ...);

/* serial.c */
void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);
int  serial_tryget(void);

/* cpu.c */
typedef void (*irq_fn)(struct regs *);
void cpu_init(void);
void irq_install(int irq, irq_fn fn);

/* timer.c */
#define HZ 100
void timer_init(u32 hz);
u32  timer_ticks(void);
void sleep_ms(u32 ms);
void rtc_read(int *y, int *mo, int *d, int *h, int *mi, int *s);

/* keyboard.c */
#define KEY_UP    0x101
#define KEY_DOWN  0x102
#define KEY_LEFT  0x103
#define KEY_RIGHT 0x104
#define KEY_HOME  0x105
#define KEY_END   0x106
#define KEY_DEL   0x107
#define KEY_PGUP  0x108
#define KEY_PGDN  0x109
#define KEY_ESC   27
#define CTRL(c)   ((c) - 'a' + 1)
void kbd_init(void);
int  kbd_getc(void);      /* blocks */
int  kbd_trygetc(void);   /* -1 if none */
void kbd_unget(int c);
int  kbd_stash(int *keys, int max);
void kbd_restore(const int *keys, int n);
int  kbd_take_ctrl_c(void);   /* consumes a pending Ctrl+C, keeps other keys */
int  kbd_caps(void);
extern void (*kbd_idle_hook)(void);

/* mem.c */
void   heap_init(void);
void  *kmalloc(size_t n);
void  *krealloc(void *p, size_t n);
void   kfree(void *p);
char  *kstrdup(const char *s);
size_t heap_used(void);
size_t heap_total(void);
extern u32 mem_kb;

/* fs.c - krillfs, an in-memory tree */
#define FS_MAX  256
#define FS_PATH 96
enum { FS_NONE = -1, FS_FILE = 0, FS_DIR = 1 };
enum { FS_OK = 0, FS_ENOENT = -1, FS_EEXIST = -2, FS_ENOTDIR = -3, FS_EISDIR = -4,
       FS_ENOTEMPTY = -5, FS_EFULL = -6, FS_ENAME = -7, FS_ENOMEM = -8, FS_EINVAL = -9 };
void fs_init(void);
int  fs_normalize(const char *cwd, const char *in, char *out);
int  fs_stat(const char *path);
int  fs_mkdir(const char *path);
int  fs_write(const char *path, const char *data, size_t len, int append);
const char *fs_read(const char *path, size_t *len);
int  fs_remove(const char *path, int recursive);
int  fs_rename(const char *from, const char *to);
int  fs_next_child(const char *dir, int *it, const char **name, int *isdir, size_t *size);
int  fs_count(void);
size_t fs_bytes(void);
const char *fs_strerror(int err);

/* claude.c */
void claude_init(void);
int  claude_online(void);
u32  claude_tokens(void);   /* tokens used in this conversation */
int  claude_quick(const char *question);

/* shell */
void shell_run(void);
void power_reboot(void);
void power_halt(void);
