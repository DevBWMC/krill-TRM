#pragma once
#include "krill.h"

#define LINE 256
#define HIST 64

/* output: either the screen or a capture buffer (for pipes and redirects) */
void sh_write(const char *s, size_t n);
void sh_putc(char c);
void sh_puts(const char *s);
void sh_printf(const char *fmt, ...);
void sh_cprintf(u8 fg, const char *fmt, ...);   /* color only reaches the screen */
void sh_err(const char *fmt, ...);              /* "stderr": always on screen, red */
int  sh_tty(void);                              /* 1 if output goes to the screen */

/* input from a pipe or '<' redirect (NULL if none) */
extern const char *sh_in;
extern size_t sh_inlen;
char *sh_slurp(int argc, char **argv, int first, size_t *len, const char *who);
int   sh_lines(char *buf, size_t len, char ***out);

extern char sh_cwd[FS_PATH];
extern int  sh_status;
int  sh_resolve(const char *in, char *out);
void sh_display_path(const char *path, char *out, size_t n);

int  sh_run_line(const char *line, int depth);
int  sh_run_script(const char *path, int depth);
int  sh_interrupted(void);
char *sh_capture(const char *line, size_t *len, int *rc);   /* caller frees */

const char *env_get(const char *name);
int  env_set(const char *name, const char *val);
int  env_unset(const char *name);
int  env_iter(int i, const char **name, const char **val);
const char *alias_get(const char *name);
int  alias_set(const char *name, const char *val);
int  alias_unset(const char *name);
int  alias_iter(int i, const char **name, const char **val);

int  hist_count(void);
const char *hist_get(int i);    /* absolute index */
int  hist_first(void);
void hist_clear(void);

struct cmd { const char *name, *usage, *help; int (*fn)(int argc, char **argv); };
extern const struct cmd sh_cmds[];
extern const int sh_ncmds;
const struct cmd *sh_find_cmd(const char *name);
int  sh_hidden_cmd(int argc, char **argv);   /* easter eggs; -1 if none */

/* themes */
struct theme { const char *name; u8 fg, bg, bar_fg, bar_bg, acc_fg, acc_bg, user, path, ok, err; };
extern const struct theme sh_themes[];
extern const int sh_nthemes;
extern const struct theme *sh_theme;
void sh_apply_theme(const struct theme *t);
void sh_status_draw(void);
void sh_fullscreen(int on);

int  kedit(const char *path);
