/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* PTY session lifecycle, input and screen inspection. */
/**
 * @file pty_session.c
 * @brief PTY session lifecycle, input, and screen inspection.
 */

#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700

#include "pty_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <pty.h>

#ifndef PTYTEST_VERSION_STRING
#define PTYTEST_VERSION_STRING "unknown"
#endif

const char *pty_version(void) { return PTYTEST_VERSION_STRING; }

/* ── Lifecycle ───────────────────────────────────────────────────────── */

/* The grace is a positive number of milliseconds below ten minutes, all
 * digits; anything else is refused, so that a typo is not a long wait. */
int pty_parse_grace_ms(const char *text, int *ms) {
    if (!text || *text < '0' || *text > '9') return -1;
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || !end || *end != '\0' || value <= 0 || value >= 600000) return -1;
    *ms = (int)value;
    return 0;
}

PtySession *pty_open(int cols, int rows) {
    PtySession *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->master_fd = -1;
    s->child_pid = -1;
    s->child_pidfd = -1;
    s->cols = cols;
    s->rows = rows;
    s->wait_until = pty_wait_until;
    if (pty_width_locale_open(&s->width) != 0) { free(s); return NULL; }
    s->screen = pty_screen_new(cols, rows, s->width);
    if (!s->screen) {
        pty_width_locale_close(s->width);
        free(s);
        return NULL;
    }

    /* A coverage build of the program under test writes its .gcda files
     * during exit, and a SIGTERM landing in the middle leaves a truncated
     * file that fails the whole coverage report.  The caller's build system
     * knows whether that is the case; an environment variable lets it say
     * so without a code change in every test.  A malformed value is ignored:
     * no grace, as without the variable. */
    int grace_ms;
    if (pty_parse_grace_ms(getenv("PTYTEST_CLOSE_GRACE_MS"), &grace_ms) == 0)
        s->close_grace_ms = grace_ms;
    return s;
}

int pty_setenv(PtySession *s, const char *name, const char *value) {
    if (!s || !name || !*name || strchr(name, '=')) return -1;
    for (size_t i = 0; i < s->env_count; i++) {
        if (strcmp(s->env[i].name, name) == 0) {
            char *v = value ? strdup(value) : NULL;
            if (value && !v) return -1;
            free(s->env[i].value);
            s->env[i].value = v;
            return 0;
        }
    }
    PtyEnvVar *grown = realloc(s->env, (s->env_count + 1) * sizeof(*grown));
    if (!grown) return -1;
    s->env = grown;
    char *n = strdup(name);
    char *v = value ? strdup(value) : NULL;
    if (!n || (value && !v)) { free(n); free(v); return -1; }
    s->env[s->env_count].name = n;
    s->env[s->env_count].value = v;
    s->env_count++;
    return 0;
}

/* Runs in the child between fork and exec. */
static void child_setup(PtySession *s) {
    /* A test runner may have ignored or blocked signals; the program under
     * test must start with the dispositions a shell would give it. */
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    signal(SIGPIPE, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGALRM, SIG_DFL);

    setenv("TERM", "xterm-256color", 1);
    setenv("LC_ALL", "en_US.UTF-8", 1);
    /* Remove COLUMNS/LINES so the program queries the PTY */
    unsetenv("COLUMNS");
    unsetenv("LINES");
    for (size_t i = 0; i < s->env_count; i++) {
        if (s->env[i].value) setenv(s->env[i].name, s->env[i].value, 1);
        else unsetenv(s->env[i].name);
    }
}

/* A pipe whose both ends are close-on-exec.  @return 0, or -1 with errno. */
static int cloexec_pipe(int p[2]) {
    if (pipe(p) < 0) return -1;
    if (fcntl(p[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(p[1], F_SETFD, FD_CLOEXEC) < 0) {
        int e = errno;
        close(p[0]);
        close(p[1]);
        errno = e;
        return -1;
    }
    return 0;
}

static void close_pair(int p[2]) {
    close(p[0]);
    close(p[1]);
}

/* The two pipes of a start, both or neither.
 * errpipe tells the parent whether exec succeeded: it is closed by a
 * successful exec, and carries errno when exec fails.  Without it a missing
 * binary is indistinguishable from a program that printed nothing, and the
 * test fails later with a misleading timeout.
 * gopipe holds the child back until the parent holds it by a pidfd: a child
 * that exits at once and is reaped by the kernel (SIGCHLD ignored) must not
 * leave its pid to be opened for another process.  The parent closing its
 * end is the go.  @return 0, or -1 with errno. */
static int start_pipes(int errpipe[2], int gopipe[2]) {
    if (cloexec_pipe(errpipe) < 0) return -1;
    if (cloexec_pipe(gopipe) < 0) {
        int e = errno;
        close_pair(errpipe);
        errno = e;
        return -1;
    }
    return 0;
}

/* The child's side of pty_run(): wait for the go, then exec; never returns. */
static void child_start(PtySession *s, const char *argv[], int errpipe[2], int gopipe[2]) {
    close(errpipe[0]);
    close(gopipe[1]);
    /* The go is the hang-up of the pipe; the parent never writes into it. */
    struct pollfd go = { .fd = gopipe[0], .events = POLLIN };
    while (poll(&go, 1, -1) < 0 && errno == EINTR) {}
    if (go.revents & POLLIN || !(go.revents & POLLHUP)) _exit(127);
    close(gopipe[0]);
    child_setup(s);
    execvp(argv[0], (char *const *)argv);
    int e = errno;
    ssize_t w = write(errpipe[1], &e, sizeof(e));
    (void)w;
    _exit(127);
}

/* Holds the child by a pidfd while it waits for the go, then lets it go.
 * @return 0, or -1 with errno after the child is killed and reaped. */
static int hold_child(PtySession *s, pid_t pid, int gopipe[2]) {
    close(gopipe[0]);
    if (pty_child_hold(s, pid) < 0) {
        /* Still waiting for the go, so the pid is certainly the child. */
        int e = errno;
        int status;
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        close(gopipe[1]);
        errno = e;
        return -1;
    }
    close(gopipe[1]);
    return 0;
}

/* The exec error the child reported through errpipe, or 0 after an exec. */
static int exec_errno(int errpipe[2]) {
    close(errpipe[1]);
    int child_errno = 0;
    ssize_t n;
    do {
        n = read(errpipe[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    close(errpipe[0]);
    return n == (ssize_t)sizeof(child_errno) ? child_errno : 0;
}

/* forkpty() cannot open the master close-on-exec.  Without the flag the
 * child of every later session inherits it, and can read and type into this
 * one.  Non-blocking: every read is driven by poll() with a deadline.
 * @return 0, or -1 with errno. */
static int master_setup(int master_fd) {
    if (fcntl(master_fd, F_SETFD, FD_CLOEXEC) < 0) return -1;
    int flags = fcntl(master_fd, F_GETFL);
    if (flags < 0 || fcntl(master_fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    return 0;
}

int pty_run(PtySession *s, const char *argv[]) {
    if (!s || !argv || !argv[0] || s->child_pid > 0 || s->master_fd >= 0) {
        errno = EINVAL;
        return -1;
    }

    struct winsize ws = {
        .ws_row = (unsigned short)s->rows,
        .ws_col = (unsigned short)s->cols
    };
    int errpipe[2], gopipe[2];
    if (start_pipes(errpipe, gopipe) < 0) return -1;

    int master_fd;
    pid_t pid = forkpty(&master_fd, NULL, NULL, &ws);
    if (pid < 0) {
        int e = errno;
        close_pair(errpipe);
        close_pair(gopipe);
        errno = e;
        return -1;
    }
    if (pid == 0) child_start(s, argv, errpipe, gopipe);

    if (hold_child(s, pid, gopipe) < 0) {
        int e = errno;
        close_pair(errpipe);
        close(master_fd);
        errno = e;
        return -1;
    }
    /* Before the wait for the exec: the master must be close-on-exec before
     * any other session can start a child. */
    int setup_errno = master_setup(master_fd) < 0 ? errno : 0;
    int child_errno = exec_errno(errpipe);
    if (child_errno || setup_errno) {
        if (!child_errno) pty_child_signal(s, SIGKILL);
        pty_child_reap(s, 1, NULL);
        close(master_fd);
        errno = child_errno ? child_errno : setup_errno;
        return -1;
    }
    s->master_fd = master_fd;
    return 0;
}

void pty_set_close_grace(PtySession *s, int ms) {
    if (s) s->close_grace_ms = ms > 0 ? ms : 0;
}

/** How long pty_close() waits after SIGTERM before it sends SIGKILL. */
#define PTY_CLOSE_TERM_MS 2000

/* Polls for the child's exit for up to @p ms; returns 1 once it is gone
 * (reaped here, or by someone else). */
static int reap_within(PtySession *s, int ms) {
    /* The clock, not a count of turns: a turn that drains a child which never
     * stops writing takes much longer than its pause. */
    long deadline = pty_now_ms() + ms;
    for (;;) {
        int gone = pty_child_reap(s, 0, NULL) != 0;
        PtyWaitStep step = pty_wait_next(pty_now_ms(), deadline, PTY_PUMP_IDLE, gone);
        if (step == PTY_WAIT_MATCHED) return 1;
        if (step != PTY_WAIT_GO_ON) return 0;
        /* Keep the PTY drained: a child blocked on a full output buffer
         * cannot reach its own exit. */
        if (s->master_fd >= 0) pty_drain(s);
        usleep(20000);
    }
}

/* A kill is loud: the test's output says which child was killed and after
 * how long, so a program that ignores SIGTERM does not pass unnoticed. */
static void kill_loudly(PtySession *s) {
    fprintf(stderr, "libptytest: pty_close: child %d did not exit within %d ms"
            " of SIGTERM; sending SIGKILL\n", (int)s->child_pid, PTY_CLOSE_TERM_MS);
    if (pty_child_signal(s, SIGKILL) < 0 && errno != ESRCH)
        fprintf(stderr, "libptytest: pty_close: SIGKILL to child %d failed: %s\n",
                (int)s->child_pid, strerror(errno));
    pid_t pid = s->child_pid;
    if (pty_child_reap(s, 1, NULL) < 0 && errno != ECHILD)
        fprintf(stderr, "libptytest: pty_close: reaping child %d failed: %s\n",
                (int)pid, strerror(errno));
}

void pty_close(PtySession *s) {
    if (!s) return;

    /* Every signal and wait goes through the pidfd: a child the kernel has
     * already reaped (SIGCHLD ignored) leaves a pid that may be another
     * process's by now, and that process is never signalled or reaped. */
    if (s->child_pidfd >= 0) {
        /* Let a child that is on its way out finish before signalling it:
         * see the comment on PTYTEST_CLOSE_GRACE_MS in pty_open(). */
        if (s->close_grace_ms > 0) reap_within(s, s->close_grace_ms);
        if (s->child_pidfd >= 0) {
            if (pty_child_signal(s, SIGTERM) == 0)
                reap_within(s, PTY_CLOSE_TERM_MS);   /* poll rather than assume a delay */
            else
                pty_child_reap(s, 0, NULL);   /* gone: reap it or let it go */
        }
        if (s->child_pidfd >= 0)   /* ignored SIGTERM, or wedged */
            kill_loudly(s);
        pty_child_release(s);
    }

    if (s->master_fd >= 0) close(s->master_fd);
    for (size_t i = 0; i < s->env_count; i++) {
        free(s->env[i].name);
        free(s->env[i].value);
    }
    free(s->env);
    pty_screen_free(s->screen);
    pty_width_locale_close(s->width);
    free(s);
}

int pty_resize(PtySession *s, int cols, int rows) {
    if (!s || cols <= 0 || rows <= 0) return -1;
    if (s->master_fd >= 0) {
        /* Bring the screen up to date first, so output produced for the old
         * size is laid out at the old size. */
        pty_drain(s);
        struct winsize ws = { .ws_row = (unsigned short)rows,
                              .ws_col = (unsigned short)cols };
        if (ioctl(s->master_fd, TIOCSWINSZ, &ws) < 0) return -1;
    }
    if (pty_screen_resize(s->screen, cols, rows) < 0) return -1;
    s->cols = cols;
    s->rows = rows;
    return 0;
}

int pty_signal(PtySession *s, int sig) {
    if (!s) return -1;
    return pty_child_signal(s, sig);   /* ESRCH once no child is held */
}

void pty_get_size(PtySession *s, int *cols, int *rows) {
    if (cols) *cols = s ? s->cols : 0;
    if (rows) *rows = s ? s->rows : 0;
}

/* ── Input ───────────────────────────────────────────────────────────── */

/* The input queue is full.  The child may itself be blocked writing output
 * nobody reads, so read while waiting for room (when @p drain). */
static PtyPump wait_for_room(PtySession *s, long remaining, int drain) {
    struct pollfd pfd = { .fd = s->master_fd,
                          .events = (short)(POLLOUT | (drain ? POLLIN : 0)) };
    int r = poll(&pfd, 1, remaining > 50 ? 50 : (int)remaining);
    if (r <= 0) return PTY_PUMP_IDLE;
    if (drain && (pfd.revents & POLLIN)) {
        pty_read_and_feed(s);
        return PTY_PUMP_DATA;
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(pfd.revents & POLLOUT))
        return PTY_PUMP_CLOSED;
    return PTY_PUMP_IDLE;
}

static int write_all(PtySession *s, const char *bytes, size_t len, int drain) {
    if (!s || s->master_fd < 0 || (!bytes && len)) return -1;
    long deadline = pty_now_ms() + 5000;
    PtyPump look = PTY_PUMP_IDLE;
    while (len > 0) {
        ssize_t n = write(s->master_fd, bytes, len);
        if (n > 0) {
            bytes += n;
            len -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) return -1;
        long now = pty_now_ms();
        PtyWaitStep step = pty_wait_next(now, deadline, look, 0);
        if (step != PTY_WAIT_GO_ON) {
            errno = pty_wait_errno(step);
            return -1;
        }
        look = wait_for_room(s, deadline - now, drain);
    }
    return 0;
}

int pty_send(PtySession *s, const char *bytes, size_t len) {
    return write_all(s, bytes, len, 1);
}

void pty_flush_responses(PtySession *s) {
    if (!s || !s->screen || s->screen->resp_len == 0) return;
    /* Never block: the answers are written while the caller's wait is
     * running, and a child that does not read its input must not stretch it.
     * What the full input queue does not take is dropped, as a terminal whose
     * reader is gone drops it. */
    if (s->master_fd >= 0) {
        const char *p = s->screen->resp;
        size_t left = s->screen->resp_len;
        while (left > 0) {
            ssize_t n = write(s->master_fd, p, left);
            if (n > 0) {
                p += n;
                left -= (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;                      /* EAGAIN or an error: drop the rest */
        }
    }
    s->screen->resp_len = 0;
}

int pty_send_key(PtySession *s, PtyKey key) {
    /* DECCKM: in application cursor mode xterm sends SS3 instead of CSI for
     * the cursor keys and Home/End, and a program that enabled it (every
     * curses program in keypad mode) recognises only that form. */
    int app = s && s->screen && s->screen->app_cursor;
    const char *seq = NULL;
    switch (key) {
    case PTY_KEY_UP:        seq = app ? "\033OA" : "\033[A"; break;
    case PTY_KEY_DOWN:      seq = app ? "\033OB" : "\033[B"; break;
    case PTY_KEY_RIGHT:     seq = app ? "\033OC" : "\033[C"; break;
    case PTY_KEY_LEFT:      seq = app ? "\033OD" : "\033[D"; break;
    case PTY_KEY_HOME:      seq = app ? "\033OH" : "\033[H"; break;
    case PTY_KEY_END:       seq = app ? "\033OF" : "\033[F"; break;
    case PTY_KEY_PGUP:      seq = "\033[5~"; break;
    case PTY_KEY_PGDN:      seq = "\033[6~"; break;
    case PTY_KEY_INSERT:    seq = "\033[2~"; break;
    case PTY_KEY_DELETE:    seq = "\033[3~"; break;
    case PTY_KEY_SHIFT_TAB: seq = "\033[Z"; break;
    case PTY_KEY_F1:        seq = "\033OP"; break;
    case PTY_KEY_F2:        seq = "\033OQ"; break;
    case PTY_KEY_F3:        seq = "\033OR"; break;
    case PTY_KEY_F4:        seq = "\033OS"; break;
    case PTY_KEY_F5:        seq = "\033[15~"; break;
    case PTY_KEY_F6:        seq = "\033[17~"; break;
    case PTY_KEY_F7:        seq = "\033[18~"; break;
    case PTY_KEY_F8:        seq = "\033[19~"; break;
    case PTY_KEY_F9:        seq = "\033[20~"; break;
    case PTY_KEY_F10:       seq = "\033[21~"; break;
    case PTY_KEY_F11:       seq = "\033[23~"; break;
    case PTY_KEY_F12:       seq = "\033[24~"; break;
    default:
        if ((int)key < 0 || (int)key > 0xFF) return -1;
        {
            char c = (char)key;
            return pty_send(s, &c, 1);
        }
    }
    return pty_send(s, seq, strlen(seq));
}

int pty_send_str(PtySession *s, const char *str) {
    if (!str) return -1;
    return pty_send(s, str, strlen(str));
}

/* ── Screen inspection ───────────────────────────────────────────────── */

static PtyCell *cell(PtySession *s, int row, int col) {
    return s ? pty_screen_cell(s->screen, row, col) : NULL;
}

const char *pty_cell_text(PtySession *s, int row, int col) {
    PtyCell *c = cell(s, row, col);
    return c ? c->ch : "";
}

int pty_cell_attr(PtySession *s, int row, int col) {
    PtyCell *c = cell(s, row, col);
    return c ? c->attr : 0;
}

int pty_cell_fg(PtySession *s, int row, int col) {
    PtyCell *c = cell(s, row, col);
    return c ? (int)c->fg : PTY_COLOR_DEFAULT;
}

int pty_cell_bg(PtySession *s, int row, int col) {
    PtyCell *c = cell(s, row, col);
    return c ? (int)c->bg : PTY_COLOR_DEFAULT;
}

int pty_cursor(PtySession *s, int *row, int *col) {
    if (!s || !s->screen) return -1;
    if (row) *row = s->screen->cur_row;
    if (col) *col = s->screen->cur_col;
    return s->screen->cursor_visible ? 1 : 0;
}

char *pty_row_text(PtySession *s, int row, char *buf, size_t size) {
    if (!buf || size == 0) return buf;
    buf[0] = '\0';
    if (!s || !s->screen || row < 0 || row >= s->rows) return buf;

    size_t pos = 0;
    for (int c = 0; c < s->cols; c++) {
        const char *ch = s->screen->cells[row * s->cols + c].ch;
        size_t len = strlen(ch);   /* 0 for the tail of a wide character */
        if (pos + len >= size) break;
        memcpy(buf + pos, ch, len);
        pos += len;
    }
    buf[pos] = '\0';

    /* Trim trailing spaces */
    while (pos > 0 && buf[pos - 1] == ' ') buf[--pos] = '\0';

    return buf;
}


/* The cells of row @p row up to its trimmed end, as pty_row_text() gives
 * the text: trailing blanks (and the empty tails of wide characters among
 * them) are not part of it. */
static int row_end(PtySession *s, int row) {
    const PtyCell *cells = &s->screen->cells[row * s->cols];
    int end = s->cols;
    while (end > 0 && (cells[end - 1].ch[0] == '\0' ||
                       strcmp(cells[end - 1].ch, " ") == 0))
        end--;
    return end;
}

/* The cells of one row up to its trimmed end. */
typedef struct {
    const PtyCell *cells;
    int end;
} RowCells;

/* Does the row text, from byte @p off of cell @p col on, begin with
 * @p text?  The cells are read as one joined string, as pty_row_text()
 * would join them. */
static int text_at(RowCells row, int col, size_t off, const char *text) {
    while (*text) {
        while (col < row.end && row.cells[col].ch[off] == '\0') {
            col++;
            off = 0;
        }
        if (col >= row.end || row.cells[col].ch[off] != *text) return 0;
        off++;
        text++;
    }
    return 1;
}

int pty_row_contains(PtySession *s, int row, const char *text) {
    if (!s || !s->screen || !text || row < 0 || row >= s->rows) return 0;
    /* Straight on the cells, with no buffer: an allocation that fails here
     * would read as "not found", and pass ASSERT_SCREEN_NOT_CONTAINS. */
    if (!*text) return 1;
    RowCells cells = { &s->screen->cells[row * s->cols], row_end(s, row) };
    for (int c = 0; c < cells.end; c++) {
        /* A match may start at any byte of a cell, as strstr() would. */
        for (size_t b = 0; cells.cells[c].ch[b]; b++)
            if (text_at(cells, c, b, text)) return 1;
    }
    return 0;
}

int pty_screen_contains(PtySession *s, const char *text) {
    if (!s || !s->screen || !text) return 0;
    for (int r = 0; r < s->rows; r++) {
        if (pty_row_contains(s, r, text)) return 1;
    }
    return 0;
}

int pty_screen_is_blank(PtySession *s) {
    if (!s || !s->screen) return 1;
    for (int i = 0; i < s->cols * s->rows; i++) {
        const char *ch = s->screen->cells[i].ch;
        if (ch[0] != ' ' || ch[1] != '\0') return 0;
    }
    return 1;
}

/* Appends what fits of @p text to @p buf (of @p size, *@p pos used), cut at
 * a character boundary.  @return 1 when all of it fit, 0 when the buffer is
 * full. */
static int put_text(char *buf, size_t size, size_t *pos, const char *text) {
    size_t len = strlen(text), room = size - 1 - *pos;
    size_t n = len;
    if (n > room) {
        n = room;
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    }
    memcpy(buf + *pos, text, n);
    *pos += n;
    return n == len;
}

char *pty_screen_text(PtySession *s, char *buf, size_t size) {
    if (!buf || size == 0) return buf;
    buf[0] = '\0';
    if (!s || !s->screen) return buf;
    /* Straight from the cells, with no buffer of its own: an allocation that
     * fails here would read as an empty screen. */
    size_t pos = 0;
    int full = 0;
    for (int r = 0; r < s->rows && !full; r++) {
        const PtyCell *cells = &s->screen->cells[r * s->cols];
        int end = row_end(s, r);
        for (int c = 0; c < end && !full; c++)
            full = !put_text(buf, size, &pos, cells[c].ch);
        if (!full && r + 1 < s->rows) full = !put_text(buf, size, &pos, "\n");
    }
    buf[pos] = '\0';
    return buf;
}

void pty_screen_dump(PtySession *s, FILE *fp) {
    if (!s || !s->screen || !fp) return;
    /* Cell by cell, with no buffer: a failed allocation must not leave the
     * failure message without its screen. */
    fprintf(fp, "    +");
    for (int c = 0; c < s->cols; c++) fputc(c % 10 == 0 ? '0' + (c / 10) % 10 : '-', fp);
    fprintf(fp, "+\n");
    for (int r = 0; r < s->rows; r++) {
        /* Untrimmed, so the frame shows where the row really ends. */
        fprintf(fp, "%3d |", r);
        for (int c = 0; c < s->cols; c++) fputs(s->screen->cells[r * s->cols + c].ch, fp);
        fputs("|\n", fp);
    }
    fprintf(fp, "    +");
    for (int c = 0; c < s->cols; c++) fputc('-', fp);
    fprintf(fp, "+\n    cursor at row %d, col %d (%s)\n",
            s->screen->cur_row, s->screen->cur_col,
            s->screen->cursor_visible ? "visible" : "hidden");
}
