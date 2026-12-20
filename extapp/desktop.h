/*
 * desktop.h - shared state and interfaces for the CatOS desktop shell.
 *
 * The shell used to live in one 1900-line desktop.c; it is now split along
 * the lines of the things it actually does:
 *
 *   dui.c    string/path helpers, directory listing buffers, popup menus
 *   dfm.c    My Computer: file manager, rename dialog, context menu
 *   dterm.c  Terminal: cmd + the real shell, and "run this .ce" windows
 *   dedit.c  Editor and the Save As dialog
 *   dset.c   Settings window and the on-disk preferences
 *   dmain.c  ce_main(): taskbar shell, desktop icons, Start menu, event loop
 *
 * Everything shares the session model introduced in v0.14: every window owns
 * an app_t, so two file managers keep separate paths and two editors keep
 * separate buffers.  `cur` always points at the session whose event is being
 * handled; the modules use small macros (see the top of each file) to reach
 * into it.
 */
#ifndef CATOS_DESKTOP_H
#define CATOS_DESKTOP_H

#include "ce_abi.h"
#include "cde.h"

#define USER_HOME "/home/user"

/* ---- layout -------------------------------------------------------- */
#define FM_CW    284
#define FM_CH    132
#define TERM_CW  300
#define TERM_CH  126
#define ED_CW    300
#define ED_CH    140
#define SA_CW    240
#define SA_CH    116
#define RN_CW    250
#define RN_CH     76

#define FS_MAX    32
#define FS_NAME   44
#define PATH_MAX  128
#define TERM_MAX  24
#define TERM_COLS 72
#define CHAR_W     4      /* logical width of one UI glyph (8x12 @ 2x) */
#define SHELL_OUT 4096
#define HIST_MAX  16
#define ED_LINES  64
#define ED_COLS   76

/* ---- start-menu tags (100..199) ------------------------------------ */
#define CMD_FM        100
#define CMD_TERM      101
#define CMD_EDITOR    102
#define CMD_DOCS      103
#define CMD_HOME      104
#define CMD_DEV       105
#define CMD_SETTINGS  106
#define CMD_PROGRAMS  107
#define CMD_PICTURES  108
#define CMD_MUSIC     109
#define CMD_HELP      110
#define CMD_ABOUT     111
#define CMD_ROOT      112
#define CMD_SHUTDOWN  190

/* ---- context-menu tags (300..499, dispatched separately) ----------- */
#define CTX_D_SHELL   300
#define CTX_D_FM      301
#define CTX_D_TERM    302
#define CTX_D_EDITOR  303
#define CTX_D_SET     304
#define CTX_D_HOME    305
#define CTX_D_SHUT    306
#define CTX_D_REFRESH 307
#define CTX_D_DESK    308

#define CTX_FM_OPEN   320
#define CTX_FM_EDIT   321
#define CTX_FM_RUN    322
#define CTX_FM_REN    323
#define CTX_FM_DEL    324
#define CTX_FM_NEWDIR 325
#define CTX_FM_NEWFILE 326
#define CTX_FM_REFRESH 327
#define CTX_FM_UP     328
#define CTX_FM_HOME   329

/* ---- window-menu tags (500+) --------------------------------------- */
#define M_FM_OPEN     500
#define M_FM_MKDIR    501
#define M_FM_MKFILE   502
#define M_FM_CLOSE    503
#define M_FM_UP       505
#define M_FM_REFRESH  506
#define M_FM_HOME     507
#define M_FM_ROOT     508
#define M_FM_DEV      509
#define M_FM_RENAME   510
#define M_FM_DELETE   511

#define M_TERM_CLEAR  520
#define M_TERM_CLOSE  521
#define M_TERM_HELP   522
#define M_TERM_ABOUT  523

#define M_ED_NEW      540
#define M_ED_SAVE     541
#define M_ED_SAVEAS   542
#define M_ED_RELOAD   543
#define M_ED_CLOSE    544

#define M_SA_HERE     560
#define M_SA_UP       561
#define M_SA_CANCEL   562

#define M_RN_OK       580
#define M_RN_CANCEL   581

#define M_SET_SAVE    750
#define M_SET_CLOSE   751

/* ---- widget tags --------------------------------------------------- */
#define TAG_FM_LIST   210
#define TAG_TERM_LIST 310
#define TAG_TERM_EDIT 311
#define TAG_SA_LIST   610
#define TAG_SA_EDIT   611
#define TAG_RN_EDIT   620

/* ---- session kinds ------------------------------------------------- */
#define AK_NONE   0
#define AK_FM     1
#define AK_TERM   2
#define AK_ED     3
#define AK_SA     4
#define AK_SET    5
#define AK_RN     6
#define MAX_APP   CDE_MAX_WINS

/* a directory listing, gathered through the ls() callback */
struct ls_buf {
    char name[FS_MAX][FS_NAME];
    int  dir[FS_MAX];
    int  n;
};

typedef struct {
    int  used, kind;
    int  win, list, edit;
    int  owner;                  /* AK_SA: editor that opened the dialog */
    /* ---- file manager / Save As ---- */
    char path[PATH_MAX];
    char names[FS_MAX][FS_NAME];
    char raw[FS_MAX][FS_NAME];
    const char *ptrs[FS_MAX];
    int  isdir[FS_MAX];
    int  count, sel, last_sel;
    unsigned last_tick;
    /* ---- terminal ---- */
    char tbuf[TERM_MAX][TERM_COLS + 1];
    const char *tptrs[TERM_MAX];
    int  tn;
    char tcwd[PATH_MAX];
    char thist[HIST_MAX][96];
    int  thist_n, thist_pos;
    /* a background job this terminal is watching (0 = idle).  A command or
     * program never runs on the desktop's own stack: it gets a job, and
     * term_pump() drains its output from the event loop. */
    int  job;
    int  job_stdin;              /* the job reads the lines we type */
    char jrow[96];               /* partial output line between polls */
    int  jrow_n;
    /* ---- editor ---- */
    char elines[ED_LINES][ED_COLS + 1];
    char epath[PATH_MAX];
    int  enlines, ecx, ecy, etop, eleft, emodified, ecw, ech;
    /* ---- settings widget ids ---- */
    int  set_wall[8], set_mouse[3], set_wheel[4], set_fold[3], set_res[2];
    int  set_status;
} app_t;

/* ---- shared globals (dmain.c) -------------------------------------- */
extern app_t  apps[MAX_APP];
extern app_t *cur;               /* session the current event belongs to */
extern app_t *fm_app;            /* last focused file manager */
extern int    quit;

int    app_alloc(int kind);
void   app_free(app_t *a);
app_t *app_by_win(int win);
app_t *app_by_widget(int wid);
void   app_foreach_close(void);

/* ---- dui.c --------------------------------------------------------- */
extern char ui_tmp_a[4096];      /* scratch for one event handler */
extern char ui_tmp_b[PATH_MAX];

int  slen(const char *s);
void scpy(char *d, const char *s);
void scpy_n(char *d, const char *s, int max);
void scat(char *d, const char *s);
int  scmp(const char *a, const char *b);
int  sstr(const char *hay, const char *needle);
int  is_space(char c);
void app_uint(char *d, unsigned v);
int  split_words(char *s, char **out, int max);

void path_clean(char *p);
void path_join(char *out, const char *base, const char *name);
void path_up(char *p);
void path_dir(char *out, const char *file);

void ui_ls_cb(int is_dir, const char *name, unsigned int size, void *ud);
void ui_lsdirs_cb(int is_dir, const char *name, unsigned int size, void *ud);
void ls_sort(struct ls_buf *b);
int  is_ce(const char *name);
int  file_kind(const char *path);     /* fs_ce_kind passthrough, cached */

/* context menus: begin collecting, add items, show.  Returns 1 when the
 * popup accepted the items. */
int  menu_open(int x, int y);
void menu_item(const char *label, int tag);
void menu_sep(void);
void menu_show(void);
void menu_close(void);

/* ---- dfm.c --------------------------------------------------------- */
void fm_open_path(const char *path);
void fm_load(const char *path);
void fm_up(void);
void fm_new_dir(void);
void fm_new_file(void);
void fm_open_row(int row);
void fm_close(void);
void fm_menu(int tag);
void fm_context_menu(int row, int x, int y);
void fm_select(int row);
int  fm_selected(void);
void fm_delete(void);
void rn_open(void);              /* rename dialog for the selection */
void rn_close(void);
void rn_confirm(void);
int  rn_is_open(void);

/* ---- dterm.c ------------------------------------------------------- */
void term_open(const char *cwd);
void term_open_app(const char *path);
void term_close(void);
void term_menu(int tag);
void term_put(const char *s);
void term_refresh(void);
void term_submit(void);
void term_history(int dir);
void term_clear(void);
void term_help(void);
void term_run_line(const char *line, const char *cwd);
void term_pump(void);            /* drain background jobs (event loop) */
int  term_job_running(void);     /* 1 while the focused terminal is busy */
int  term_edit_tag(void);

/* ---- dedit.c ------------------------------------------------------- */
void ed_open(const char *path);
void ed_close(void);
void ed_menu(int tag);
void ed_render(void);
void ed_key(int k);
void ed_resize(int cw, int ch);
void ed_wheel(int rows);
void sa_open(void);
void sa_close(void);
void sa_refresh(void);            /* reload the directory listing */
void sa_confirm(void);
void sa_enter(int row);

/* ---- dset.c -------------------------------------------------------- */
void cfg_load(void);
void cfg_apply(void);
void set_open(void);
void set_close(void);
void set_menu(int tag);
void set_click(app_t *a, int tag);

/* ---- dmain.c ------------------------------------------------------- */
int  run_ce_path(const char *path);   /* 1 = launched, 0 = not a program */

#endif
