/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* Internal structures shared by the library's source files and the unit tests. */
#ifndef PTY_INTERNAL_H
#define PTY_INTERNAL_H

/**
 * @file pty_internal.h
 * @brief Internal data structures shared between libptytest modules.
 *
 * Nothing here is part of the installed interface.  The unit tests link the
 * static library and use these directly; consumers see only ptytest.h.
 */

#include "ptytest.h"
#include <stdint.h>
#include <sys/types.h>

/* ── Screen cell ─────────────────────────────────────────────────────── */

/** Room for a base character and a few combining marks, in UTF-8. */
#define PTY_CELL_BYTES 32

typedef struct {
    char    ch[PTY_CELL_BYTES]; /**< UTF-8 text; "" for a wide char's 2nd column */
    int     attr;               /**< PTY_ATTR_* bitmask */
    int32_t fg;                 /**< Foreground colour, see ptytest.h */
    int32_t bg;                 /**< Background colour, see ptytest.h */
    uint8_t width;              /**< 1 normal, 2 wide head, 0 wide tail */
} PtyCell;

/* ── Parser state ────────────────────────────────────────────────────── */

typedef enum {
    PS_GROUND = 0,
    PS_ESC,          /**< after ESC */
    PS_ESC_INT,      /**< ESC followed by intermediate byte(s) */
    PS_CSI,          /**< collecting CSI parameters and intermediates */
    PS_CSI_IGNORE,   /**< malformed CSI: swallow until the final byte */
    PS_OSC,          /**< OSC string, ends with BEL or ST */
    PS_STR,          /**< DCS / SOS / PM / APC string, ends with ST */
} PtyParseState;

#define PTY_CSI_MAX_PARAMS 32
#define PTY_RESP_MAX       256

/* ── Character width: a port ─────────────────────────────────────────── */

/**
 * The display width of a code point, as the program under test measures it:
 * 0 (combining), 1 or 2.  The emulator and the comparison only call it; the
 * edge (pty_width.c) implements it from the host's UTF-8 locale.  A port
 * whose char_width is NULL means the pure table, pty_char_width_table().
 */
typedef struct {
    int  (*char_width)(void *ctx, uint32_t cp);
    void  *ctx;
} PtyWidthPort;

/* ── Virtual screen buffer ───────────────────────────────────────────── */

typedef struct PtyScreen {
    int      cols, rows;
    PtyWidthPort width;         /**< how wide a code point is; not owned */
    int      cur_row, cur_col;
    int      cur_attr;          /**< Current SGR attribute state */
    int32_t  cur_fg, cur_bg;    /**< Current colours */
    int      pending_wrap;      /**< cursor is past the last column */
    int      top, bottom;       /**< scrolling region, inclusive, 0-based */

    /* Modes */
    int      cursor_visible;    /**< DECTCEM (?25) */
    int      autowrap;          /**< DECAWM (?7) */
    int      origin_mode;       /**< DECOM (?6) */
    int      insert_mode;       /**< IRM (4) */
    int      app_cursor;        /**< DECCKM (?1) */
    int      alt_active;        /**< alternate screen in use */
    int      g0_graphics;       /**< G0 = DEC special graphics */
    int      g1_graphics;       /**< G1 = DEC special graphics */
    int      shift_out;         /**< SO: G1 invoked into GL */

    /* Saved cursor (DECSC / CSI s / ?1049) */
    int      sv_row, sv_col, sv_attr, sv_wrap, sv_g0, sv_origin;
    int32_t  sv_fg, sv_bg;

    PtyCell *cells;             /**< active buffer, rows x cols */
    PtyCell *main_cells;        /**< normal screen */
    PtyCell *alt_cells;         /**< alternate screen */
    uint8_t *tabs;              /**< 1 where a tab stop is set, per column */

    /* Last printed character, for REP (CSI b) */
    uint32_t last_cp;

    /* Parser */
    PtyParseState state;
    int      params[PTY_CSI_MAX_PARAMS];
    uint8_t  param_sub[PTY_CSI_MAX_PARAMS]; /**< 1 = introduced by ':' */
    int      nparams;
    int      param_started;     /**< digits seen for the current param */
    char     csi_private;       /**< '?', '>', '=', '<' or 0 */
    char     intermediate;      /**< last intermediate byte or 0 */
    int      str_esc;           /**< ESC seen inside a string state */

    /* UTF-8 decoder */
    uint32_t utf8_cp;
    int      utf8_need;
    int      utf8_len;     /* continuation bytes the lead byte announced */

    /* Bytes the terminal answers with (DSR, DA), for the session to send */
    char     resp[PTY_RESP_MAX];
    size_t   resp_len;
} PtyScreen;

/** A blank screen; @p width is kept, not owned (its owner outlives it). */
PtyScreen  *pty_screen_new(int cols, int rows, PtyWidthPort width);
void        pty_screen_free(PtyScreen *scr);
void        pty_screen_feed(PtyScreen *scr, const char *data, size_t len);
int         pty_screen_resize(PtyScreen *scr, int cols, int rows);
PtyCell    *pty_screen_cell(PtyScreen *scr, int row, int col);

/** Display width of a code point on this screen: 0, 1 or 2 (ASCII is 1). */
int         pty_screen_char_width(const PtyScreen *scr, uint32_t cp);

/** The fallback width without a locale: a pure table, 0, 1 or 2. */
int         pty_char_width_table(uint32_t cp);

/** The edge: fills @p port from the host's UTF-8 locale (C.UTF-8, else
 *  en_US.UTF-8), or with the table port (char_width NULL) when the host has
 *  none.  @return 0, or -1 when out of memory.  Release it with
 *  pty_width_locale_close(). */
int          pty_width_locale_open(PtyWidthPort *port);
void         pty_width_locale_close(PtyWidthPort port);

/* ── PTY session ─────────────────────────────────────────────────────── */

typedef struct {
    char *name;
    char *value;   /**< NULL = unset */
} PtyEnvVar;

struct PtySession {
    int        master_fd;
    pid_t      child_pid;     /**< for "is one running" only: never signalled or waited by number */
    int        child_pidfd;   /**< the child, held so a reused pid is never hit (pty_child.c) */
    int        cols, rows;
    int        close_grace_ms;
    PtyWidthPort width;   /**< owned: closed after the screen is freed */
    /** The wait port: pumps the PTY until @p pred holds or @p timeout_ms
     *  passes (pty_wait_until() of pty_sync.c, set by pty_open()).  The
     *  comparison waits only through it, so it reaches no poll or clock. */
    int (*wait_until)(PtySession *s, PtyPredicate pred, void *ctx, int timeout_ms);
    PtyScreen *screen;
    PtyEnvVar *env;
    size_t     env_count;
    int        exit_signal;   /**< the signal of the last reaped status, 0: none */
};

/* ── The session's child (pty_child.c) ──────────────────────────────── */

/** Holds @p pid as the session's child through a pidfd; sets child_pid and
 *  child_pidfd.  Call it while the child cannot yet exit.  @return 0, or -1
 *  with errno (child_pid and child_pidfd untouched). */
int  pty_child_hold(PtySession *s, pid_t pid);
/** Closes the pidfd and forgets the child (child_pid = child_pidfd = -1). */
void pty_child_release(PtySession *s);
/** Sends @p sig to the held child.  @return 0, or -1 with errno (ESRCH: no
 *  child is held, or it has been reaped).  A reused pid is never signalled. */
int  pty_child_signal(PtySession *s, int sig);
/** Reaps the held child; @p block waits for it to exit.  @return 1 reaped
 *  (@p exit_code, if not NULL: 0..255, or -1 when killed by a signal, whose
 *  number goes to s->exit_signal), 0 still
 *  running (only when !block), -1 with errno (ECHILD: none held, or reaped by
 *  someone else).  On 1 and -1 the child is released. */
int  pty_child_reap(PtySession *s, int block, int *exit_code);

/** Parses the value of PTYTEST_CLOSE_GRACE_MS: decimal digits, 1 to
 *  599999.  @return 0 with @p ms set; -1 (ms untouched) for NULL, "" or any
 *  other text. */
int  pty_parse_grace_ms(const char *text, int *ms);

/* ── The decision of a wait (pty_wait.c, pure) ───────────────────────── */

/** What one look at the PTY gave. */
typedef enum {
    PTY_PUMP_CLOSED = -1,   /**< the child closed the PTY (EOF, EIO, hang-up) */
    PTY_PUMP_IDLE   = 0,    /**< nothing arrived within the slice */
    PTY_PUMP_DATA   = 1,    /**< output was processed (or the wait was interrupted) */
} PtyPump;

/** What a wait loop does next, and why it stops. */
typedef enum {
    PTY_WAIT_GO_ON = 0,     /**< look again */
    PTY_WAIT_MATCHED,       /**< the condition holds */
    PTY_WAIT_TIMED_OUT,     /**< the deadline passed first */
    PTY_WAIT_CLOSED,        /**< the child closed the PTY first */
} PtyWaitStep;

/** The decision after one look: matched wins, then a closed PTY, then the
 *  deadline (@p now_ms >= @p deadline_ms); otherwise go on.  Pure. */
PtyWaitStep pty_wait_next(long now_ms, long deadline_ms, PtyPump pump, int matched);

/** The errno a failed wait reports: ETIMEDOUT, EPIPE; 0 for the others. */
int         pty_wait_errno(PtyWaitStep step);

/** Reads once from the master and feeds the screen.
 *  @return bytes read, 0 on EOF/EIO, -2 when nothing is available. */
int  pty_read_and_feed(PtySession *s);

/** Sends whatever the emulator wants to answer to the child. */
void pty_flush_responses(PtySession *s);

/** Monotonic clock in milliseconds. */
long pty_now_ms(void);

#endif /* PTY_INTERNAL_H */
