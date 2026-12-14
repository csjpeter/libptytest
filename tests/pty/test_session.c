/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* PTY tests of the session lifecycle, input, resize and exit handling. */
/**
 * @file test_session.c
 * @brief PTY tests: real programs through a real pseudo-terminal, using
 *        only the public interface of the shared library.
 */

#include "test_helpers.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

#ifndef PTY_FIXTURE
#error "PTY_FIXTURE must name the fixture binary"
#endif
#ifndef PTY_TEST_TMPDIR
#error "PTY_TEST_TMPDIR must name the build-tree scratch directory"
#endif

int g_tests_run = 0;
int g_tests_failed = 0;

/* A text that must contain @p needle; the text is printed when it does not. */
#define ASSERT_HAS(text, needle, msg) do { \
    g_tests_run++; \
    if (!strstr(text, needle)) { \
        PTY_ASSERT_FAIL_("%s: \"%s\" is missing; the text was:\n%s", \
                         msg, needle, text); \
        return; \
    } \
} while (0)

/* ── The messages of failed assertions, captured ─────────────────────── */

/* The macros write to PTY_ASSERT_OUT where they are expanded, so these
 * helpers write into a capture. */
static FILE *g_capture;
static PtySession *g_capture_s;
static int g_capture_ms;
#undef PTY_ASSERT_OUT
#define PTY_ASSERT_OUT g_capture
static void exit_status_0_captured(void) { ASSERT_EXIT_STATUS(g_capture_s, 0, g_capture_ms); }
#undef PTY_ASSERT_OUT
#define PTY_ASSERT_OUT stdout

/* Runs @p fn, which must fail exactly one assertion, with its message in a
 * buffer instead of the output and without evidence files; the counters
 * stay as they were.  @return the message (free() it) when fn failed once,
 * else NULL. */
static char *failure_message(void (*fn)(void)) {
    char *said = NULL;
    size_t len = 0;
    const char *outer = getenv("PTYTEST_EVIDENCE_DIR");
    char *saved = outer ? strdup(outer) : NULL;
    unsetenv("PTYTEST_EVIDENCE_DIR");
    g_capture = open_memstream(&said, &len);
    int once = 0;
    if (g_capture) {
        int failed = g_tests_failed, run = g_tests_run;
        fn();
        once = g_tests_failed == failed + 1 && g_tests_run == run + 1;
        g_tests_failed = failed;
        g_tests_run = run;
        fclose(g_capture);
    } else {
        perror("open_memstream");
    }
    if (saved) setenv("PTYTEST_EVIDENCE_DIR", saved, 1);
    free(saved);
    if (!once) {
        free(said);
        return NULL;
    }
    return said;
}

/* pty_close(@p s) with what it writes to stderr in @p buf.
 * @return 0, or -1 when stderr could not be redirected (perror says why). */
static int close_capturing_stderr(PtySession *s, char *buf, size_t size) {
    int p[2];
    buf[0] = '\0';
    if (pipe(p) < 0) {
        perror("pipe");
        return -1;
    }
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    if (saved < 0 || dup2(p[1], STDERR_FILENO) < 0) {
        perror("dup/dup2 of stderr");
        close(p[0]);
        close(p[1]);
        if (saved >= 0) close(saved);
        return -1;
    }
    close(p[1]);
    pty_close(s);
    fflush(stderr);
    dup2(saved, STDERR_FILENO);   /* the last writer of the pipe goes */
    close(saved);
    size_t got = 0;
    ssize_t n;
    while (got + 1 < size && (n = read(p[0], buf + got, size - 1 - got)) != 0) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            perror("read of the captured stderr");
            break;
        }
        got += (size_t)n;
    }
    buf[got] = '\0';
    close(p[0]);
    return 0;
}

/* ── Running programs ────────────────────────────────────────────────── */

static void test_echo(void) {
    const char *argv[] = { "echo", "Hello PTY", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    ASSERT_WAIT_FOR(s, "Hello PTY", TEST_WAIT_MS);
    ASSERT_ROW_CONTAINS(s, 0, "Hello PTY");
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

static void test_cat_interactive(void) {
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    ASSERT(pty_send_str(s, "test123\n") == 0, "send");
    /* The tty echoes the line, then cat prints it again: wait for both. */
    const char *const twice[] = { "test123", "test123", NULL };
    ASSERT_WAIT_REGION(s, PTY_REGION(0, 0, 2, 0), twice, TEST_WAIT_MS);
    ASSERT_ROW_CONTAINS(s, 0, "test123");
    ASSERT_ROW_CONTAINS(s, 1, "test123");
    ASSERT(pty_wait_until(s, (PtyPredicate)NULL, NULL, 10) == -1, "NULL predicate");
    pty_send_key(s, PTY_KEY_CTRL_D);
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

static void test_missing_program_fails_at_run(void) {
    PtySession *s = pty_open(40, 10);
    ASSERT(s != NULL, "pty_open");
    const char *argv[] = { "/nonexistent/ptytest-no-such-program", NULL };
    errno = 0;
    int rc = test_pty_run(s, argv);
    int e = errno;
    pty_close(s);
    ASSERT(rc == -1, "pty_run reports the failed exec");
    ASSERT(e == ENOENT, "with the exec errno");
}

/* A child that exits at once: the wait ends on the closed terminal and says
 * so (EPIPE), instead of reading as a slow program (ETIMEDOUT). */
static void test_wait_reports_closed_terminal(void) {
    const char *argv[] = { "true", NULL };
    PtySession *s = test_pty_start(20, 3, argv);
    errno = 0;
    int rc = pty_wait_for(s, "never printed", TEST_WAIT_MS);
    int e = errno;
    pty_close(s);
    ASSERT(rc == -1, "the text never comes");
    if (e != EPIPE) printf("  errno %d (%s), expected EPIPE\n", e, strerror(e));
    ASSERT(e == EPIPE, "the reason is the closed terminal, not the time");
}

/* A child that lives and prints nothing: the time runs out. */
static void test_wait_reports_timeout(void) {
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(20, 3, argv);
    errno = 0;
    int rc = pty_wait_for(s, "never printed", 50);
    int e = errno;
    pty_close(s);
    ASSERT(rc == -1, "the text never comes");
    if (e != ETIMEDOUT) printf("  errno %d (%s), expected ETIMEDOUT\n", e, strerror(e));
    ASSERT(e == ETIMEDOUT, "the reason is the time");
}

static void test_run_twice_is_refused(void) {
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(20, 5, argv);
    errno = 0;
    ASSERT(test_pty_run(s, argv) == -1 && errno == EINVAL, "second pty_run refused");
    pty_close(s);
}

/* A later session's child must not hold an earlier session's PTY master: it
 * could read and type into that session, and keep its terminal open. */
static void test_later_child_has_no_earlier_master(void) {
    const char *argv_a[] = { "cat", NULL };
    PtySession *a = test_pty_start(40, 5, argv_a);
    const char *argv_b[] = { PTY_FIXTURE, "masters", NULL };
    PtySession *b = test_pty_start(40, 5, argv_b);
    ASSERT_WAIT_FOR(b, "MASTERS=", TEST_WAIT_MS);
    ASSERT_ROW_CONTAINS(b, 0, "MASTERS=0");
    ASSERT_EXIT_STATUS(b, 0, TEST_WAIT_MS);
    pty_close(b);
    pty_close(a);
}

/* ── Environment ─────────────────────────────────────────────────────── */

static void test_default_environment(void) {
    const char *argv[] = { PTY_FIXTURE, "env", "TERM", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT_WAIT_FOR(s, "TERM=xterm-256color", TEST_WAIT_MS);
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);

    setenv("COLUMNS", "999", 1);
    const char *argv2[] = { PTY_FIXTURE, "env", "COLUMNS", NULL };
    s = test_pty_start(40, 5, argv2);
    ASSERT_WAIT_FOR(s, "COLUMNS unset", TEST_WAIT_MS);
    pty_close(s);
    unsetenv("COLUMNS");
}

static void test_setenv_override_and_unset(void) {
    PtySession *s = pty_open(40, 5);
    ASSERT(s != NULL, "pty_open");
    ASSERT(pty_setenv(s, "TERM", "vt100") == 0, "override TERM");
    const char *argv[] = { PTY_FIXTURE, "env", "TERM", NULL };
    ASSERT(test_pty_run(s, argv) == 0, "pty_run");
    ASSERT_WAIT_FOR(s, "TERM=vt100", TEST_WAIT_MS);
    pty_close(s);

    /* The test's own environment is untouched, and an unset reaches the
     * child even for a variable the parent has. */
    setenv("PTYTEST_PROBE", "parent", 1);
    s = pty_open(40, 5);
    ASSERT(s != NULL, "pty_open");
    ASSERT(pty_setenv(s, "PTYTEST_PROBE", NULL) == 0, "unset");
    const char *argv2[] = { PTY_FIXTURE, "env", "PTYTEST_PROBE", NULL };
    ASSERT(test_pty_run(s, argv2) == 0, "pty_run");
    ASSERT_WAIT_FOR(s, "PTYTEST_PROBE unset", TEST_WAIT_MS);
    pty_close(s);
    ASSERT(strcmp(getenv("PTYTEST_PROBE"), "parent") == 0, "parent env unchanged");
    unsetenv("PTYTEST_PROBE");
}

/* ── Keys ────────────────────────────────────────────────────────────── */

/* Sends a key and waits for the fixture to report its bytes. */
static int key_gives(PtySession *s, PtyKey key, const char *hex) {
    char want[64];
    snprintf(want, sizeof(want), "K:%s", hex);
    if (pty_send_key(s, key) != 0) return 0;
    int ok = pty_wait_for(s, want, TEST_WAIT_MS) == 0;
    if (!ok) pty_screen_dump(s, stdout);
    /* Clear the screen so the next key's answer is not confused with this
     * one's. */
    pty_feed(s, "\033[2J\033[H", 7);
    return ok;
}

static void test_keys_normal_mode(void) {
    const char *argv[] = { PTY_FIXTURE, "keys", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    ASSERT_WAIT_FOR(s, "READY", TEST_WAIT_MS);
    ASSERT(key_gives(s, PTY_KEY_UP, "1b5b41"), "Up is CSI A");
    ASSERT(key_gives(s, PTY_KEY_DOWN, "1b5b42"), "Down is CSI B");
    ASSERT(key_gives(s, PTY_KEY_RIGHT, "1b5b43"), "Right is CSI C");
    ASSERT(key_gives(s, PTY_KEY_LEFT, "1b5b44"), "Left is CSI D");
    ASSERT(key_gives(s, PTY_KEY_HOME, "1b5b48"), "Home is CSI H");
    ASSERT(key_gives(s, PTY_KEY_END, "1b5b46"), "End is CSI F");
    ASSERT(key_gives(s, PTY_KEY_PGUP, "1b5b357e"), "PgUp");
    ASSERT(key_gives(s, PTY_KEY_PGDN, "1b5b367e"), "PgDn");
    ASSERT(key_gives(s, PTY_KEY_INSERT, "1b5b327e"), "Insert");
    ASSERT(key_gives(s, PTY_KEY_DELETE, "1b5b337e"), "Delete");
    ASSERT(key_gives(s, PTY_KEY_SHIFT_TAB, "1b5b5a"), "Shift-Tab");
    ASSERT(key_gives(s, PTY_KEY_F1, "1b4f50"), "F1");
    ASSERT(key_gives(s, PTY_KEY_F2, "1b4f51"), "F2");
    ASSERT(key_gives(s, PTY_KEY_F3, "1b4f52"), "F3");
    ASSERT(key_gives(s, PTY_KEY_F4, "1b4f53"), "F4");
    ASSERT(key_gives(s, PTY_KEY_F5, "1b5b31357e"), "F5");
    ASSERT(key_gives(s, PTY_KEY_F6, "1b5b31377e"), "F6");
    ASSERT(key_gives(s, PTY_KEY_F7, "1b5b31387e"), "F7");
    ASSERT(key_gives(s, PTY_KEY_F8, "1b5b31397e"), "F8");
    ASSERT(key_gives(s, PTY_KEY_F9, "1b5b32307e"), "F9");
    ASSERT(key_gives(s, PTY_KEY_F10, "1b5b32317e"), "F10");
    ASSERT(key_gives(s, PTY_KEY_F11, "1b5b32337e"), "F11");
    ASSERT(key_gives(s, PTY_KEY_F12, "1b5b32347e"), "F12");
    ASSERT(key_gives(s, PTY_KEY_ENTER, "0d"), "Enter is CR");
    ASSERT(key_gives(s, PTY_KEY_TAB, "09"), "Tab");
    ASSERT(key_gives(s, PTY_KEY_BACK, "7f"), "Backspace is DEL");
    ASSERT(key_gives(s, PTY_KEY_ESC, "1b"), "Esc");
    ASSERT(key_gives(s, PTY_KEY_CTRL('x'), "18"), "Ctrl-X");
    ASSERT(key_gives(s, PTY_KEY_CTRL_C, "03"), "Ctrl-C (raw mode: a byte)");
    ASSERT(pty_send_str(s, "q") == 0, "quit");
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

static void test_keys_application_mode(void) {
    const char *argv[] = { PTY_FIXTURE, "appkeys", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    ASSERT_WAIT_FOR(s, "READY", TEST_WAIT_MS);
    ASSERT(key_gives(s, PTY_KEY_UP, "1b4f41"), "Up is SS3 A under DECCKM");
    ASSERT(key_gives(s, PTY_KEY_DOWN, "1b4f42"), "Down is SS3 B");
    ASSERT(key_gives(s, PTY_KEY_RIGHT, "1b4f43"), "Right is SS3 C");
    ASSERT(key_gives(s, PTY_KEY_LEFT, "1b4f44"), "Left is SS3 D");
    ASSERT(key_gives(s, PTY_KEY_HOME, "1b4f48"), "Home is SS3 H");
    ASSERT(key_gives(s, PTY_KEY_END, "1b4f46"), "End is SS3 F");
    ASSERT(key_gives(s, PTY_KEY_PGUP, "1b5b357e"), "PgUp is unaffected");
    pty_send_str(s, "q");
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

/* ── Terminal answers and window size ────────────────────────────────── */

static void test_cursor_position_report(void) {
    const char *argv[] = { PTY_FIXTURE, "dsr", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    /* A program that asks where the cursor is blocks until the terminal
     * answers; the emulator has to answer like a real one. */
    ASSERT_WAIT_FOR(s, "REPLY:ESC[5;10R", TEST_WAIT_MS);
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

static void test_resize_delivers_sigwinch(void) {
    const char *argv[] = { PTY_FIXTURE, "winch", NULL };
    PtySession *s = test_pty_start(40, 10, argv);
    ASSERT_WAIT_FOR(s, "SIZE:40x10", TEST_WAIT_MS);
    ASSERT(pty_resize(s, 60, 15) == 0, "resize");
    ASSERT_WAIT_FOR(s, "SIZE:60x15", TEST_WAIT_MS);
    int cols, rows;
    pty_get_size(s, &cols, &rows);
    ASSERT(cols == 60 && rows == 15, "the screen follows the new size");
    pty_send_str(s, "q");
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

/* ── A full screen, cell for cell ────────────────────────────────────── */

static void test_full_screen_frame(void) {
    const char *argv[] = { PTY_FIXTURE, "frame", NULL };
    PtySession *s = test_pty_start(20, 8, argv);

    const char *const expected[] = {
        "",
        "  ┌──────────┐",
        "  │ Title    │",
        "  │> item 1  │",
        "  └──────────┘",
        "",
        "status: ok",
        NULL
    };
    /* The frame is drawn in several writes: wait for the whole picture,
     * not for a word of it. */
    ASSERT_WAIT_SCREEN(s, expected, TEST_WAIT_MS);

    /* What the text cannot show: attributes and colours, cell by cell. */
    ASSERT_CELL_ATTR_EQ(s, 2, 2, PTY_ATTR_NONE);              /* border */
    ASSERT_CELL_BG(s, 2, 2, PTY_BG_DEFAULT);
    ASSERT_CELL_ATTR_EQ(s, 2, 4, PTY_ATTR_BOLD);              /* title */
    ASSERT_CELL_BG(s, 2, 4, PTY_BG_BLUE);
    ASSERT_CELL_BG(s, 2, 12, PTY_BG_BLUE);                    /* padding too */
    ASSERT_CELL_BG(s, 2, 13, PTY_BG_DEFAULT);
    ASSERT_CELL_ATTR_EQ(s, 3, 3, PTY_ATTR_REVERSE);           /* selection */
    ASSERT_CELL_ATTR_EQ(s, 3, 12, PTY_ATTR_REVERSE);
    ASSERT_CELL_ATTR_EQ(s, 3, 13, PTY_ATTR_NONE);
    ASSERT_CELL_FG(s, 6, 0, PTY_FG_RED);                      /* status */
    ASSERT_CELL_FG(s, 6, 6, PTY_FG_RED);
    ASSERT_CELL_FG(s, 6, 8, PTY_FG_DEFAULT);
    int r, c;
    ASSERT(pty_cursor(s, &r, &c) == 0, "cursor hidden while drawing");

    /* The box alone, as a region, and its styles as a map. */
    PtyRegion box = PTY_REGION(1, 2, 4, 12);
    box.label = "box";
    const char *const box_text[] = {
        "┌──────────┐",
        "│ Title    │",
        "│> item 1  │",
        "└──────────┘",
        NULL
    };
    ASSERT_REGION_EQ(s, box, box_text);
    static const PtyStyleKey legend[] = {
        { '.', PTY_ATTR_NONE,    PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 'T', PTY_ATTR_BOLD,    PTY_FG_DEFAULT, PTY_BG_BLUE },
        { 'R', PTY_ATTR_REVERSE, PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 0, 0, 0, 0 }
    };
    const char *const box_style[] = {
        "............",
        ".TTTTTTTTTT.",
        ".RRRRRRRRRR.",
        "............",
        NULL
    };
    ASSERT_REGION_STYLE(s, box, box_style, legend);

    pty_send_str(s, "q");
    ASSERT_WAIT_FOR(s, "BYE", TEST_WAIT_MS);
    ASSERT_SCREEN_NOT_CONTAINS(s, "Title");   /* back on the main screen */
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

/* ── Exit, settle and close ──────────────────────────────────────────── */

static void test_wait_region_times_out_with_report(void) {
    const char *argv[] = { PTY_FIXTURE, "frame", NULL };
    PtySession *s = test_pty_start(20, 8, argv);
    PtyRegion status = PTY_REGION(6, 0, 1, 0);
    status.label = "status";
    const char *const ok[] = { "status: ok", NULL };
    ASSERT_WAIT_REGION(s, status, ok, TEST_WAIT_MS);
    const char *const failed[] = { "status: failed", NULL };
    char report[4096];
    ASSERT(pty_wait_region(s, &status, failed, 300, report, sizeof(report)) == 1,
           "a picture that never comes: the final comparison's result");
    ASSERT(strstr(report, "region \"status\" rows 6-6, cols 0-19") != NULL &&
           strstr(report, "+    6 |status: ok") != NULL,
           "with the report of the screen at the timeout");
    static const PtyStyleKey legend[] = {
        { '.', PTY_ATTR_NONE, PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 'r', PTY_ATTR_NONE, PTY_FG_RED, PTY_BG_DEFAULT },
        { 0, 0, 0, 0 }
    };
    const char *const red[] = { "rrrrrrr...", NULL };
    ASSERT_WAIT_REGION_STYLE(s, status, red, legend, TEST_WAIT_MS);
    pty_send_str(s, "q");
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    pty_close(s);
}

static void test_wait_exit_status(void) {
    const char *argv[] = { PTY_FIXTURE, "exit", "3", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT_EXIT_STATUS(s, 3, TEST_WAIT_MS);
    ASSERT(pty_exit_signal(s) == 0, "an exit by itself has no signal");
    errno = 0;
    ASSERT(pty_wait_exit(s, 100) == -1, "second wait finds no child");
    ASSERT(errno == ECHILD, "errno names the missing child");
    g_capture_s = s;
    g_capture_ms = 100;
    char *said = failure_message(exit_status_0_captured);
    ASSERT(said != NULL, "EXIT_STATUS fails when there is no child");
    ASSERT_HAS(said, "there is no child to wait for", "the message names the missing child");
    free(said);
    pty_close(s);   /* safe after the child was reaped */
    errno = 0;
    ASSERT(pty_wait_exit(NULL, 100) == -1 && errno == EINVAL, "NULL session: EINVAL");
    ASSERT(pty_exit_signal(NULL) == 0, "NULL session: no signal");
}

static void test_wait_exit_drains_output(void) {
    const char *argv[] = { "sh", "-c", "echo done; exit 0", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    ASSERT_SCREEN_CONTAINS(s, "done");
    pty_close(s);
}

static void test_wait_exit_timeout(void) {
    const char *argv[] = { "sleep", "30", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    errno = 0;
    ASSERT(pty_wait_exit(s, 200) == -1, "gives up instead of hanging");
    ASSERT(errno == ETIMEDOUT, "errno names the timeout");
    ASSERT(pty_exit_signal(s) == 0, "a running child has no signal yet");
    g_capture_s = s;
    g_capture_ms = 50;
    char *said = failure_message(exit_status_0_captured);
    ASSERT(said != NULL, "EXIT_STATUS fails on a timeout");
    ASSERT_HAS(said, "the child did not exit within 50 ms", "the message names the timeout");
    free(said);
    char err[1024];
    /* still the owner of the child: terminates it, and quietly (it obeys SIGTERM) */
    ASSERT(close_capturing_stderr(s, err, sizeof(err)) == 0, "stderr captured");
    ASSERT(err[0] == '\0', "a child that obeys SIGTERM is closed without a word");
}

static void test_close_kills_deaf_child_loudly(void) {
    /* A child that ignores SIGTERM is killed after the limit, and the test's
     * stderr says so: a kill is never silent. */
    const char *argv[] = { PTY_FIXTURE, "deaf", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT_WAIT_FOR(s, "DEAF-READY", TEST_WAIT_MS);
    char err[1024];
    ASSERT(close_capturing_stderr(s, err, sizeof(err)) == 0, "stderr captured");
    ASSERT_HAS(err, "libptytest: pty_close: child ", "the kill names the child");
    ASSERT_HAS(err, " did not exit within 2000 ms of SIGTERM; sending SIGKILL",
               "the kill names the limit");
}

static void test_wait_exit_killed_by_signal(void) {
    const char *argv[] = { "sleep", "30", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT(pty_signal(s, SIGTERM) == 0, "signal delivered");
    errno = 0;
    ASSERT(pty_wait_exit(s, TEST_WAIT_MS) == -1, "death by signal is not an exit status");
    ASSERT(errno == ECANCELED, "errno says killed");
    ASSERT(pty_exit_signal(s) == SIGTERM, "the signal of the reaped status is kept");
    ASSERT(pty_signal(s, SIGTERM) == -1, "no child left to signal");
    pty_close(s);

    /* The assertion names the signal: a crash does not read as a slow program. */
    const char *argv2[] = { "sleep", "30", NULL };
    s = test_pty_start(40, 5, argv2);
    ASSERT(pty_signal(s, SIGTERM) == 0, "signal delivered");
    g_capture_s = s;
    g_capture_ms = TEST_WAIT_MS;
    char *said = failure_message(exit_status_0_captured);
    ASSERT(said != NULL, "EXIT_STATUS fails on a killed child");
    char want[64];
    snprintf(want, sizeof(want), "killed by signal %d", SIGTERM);
    ASSERT_HAS(said, want, "the message names the signal");
    free(said);
    pty_close(s);
}

static void test_chatty_child_does_not_deadlock(void) {
    /* More output than a PTY buffer holds: without draining while waiting,
     * the child would block writing and the wait would never return. */
    const char *argv[] = { PTY_FIXTURE, "flood", "3000", NULL };
    PtySession *s = test_pty_start(60, 10, argv);
    ASSERT_EXIT_STATUS(s, 0, 10000);
    ASSERT_SCREEN_CONTAINS(s, "FLOOD-END");
    ASSERT_SCREEN_CONTAINS(s, "line-02999");
    pty_close(s);
}

static void test_large_input_does_not_deadlock(void) {
    /* cat echoes while we write: the input queue and the output queue fill
     * together, and pty_send() has to read while it waits to write. */
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(80, 10, argv);
    static char big[200 * 101 + 32];
    size_t pos = 0;
    for (int i = 0; i < 200; i++) {
        memset(big + pos, 'a' + i % 26, 99);
        pos += 99;
        big[pos++] = '\r';   /* ICRNL turns it into a newline */
        big[pos++] = '\n';
    }
    memcpy(big + pos, "INPUT-END\r", 10);
    pos += 10;
    ASSERT(pty_send(s, big, pos) == 0, "large input written");
    ASSERT_WAIT_FOR(s, "INPUT-END", 10000);
    pty_close(s);
}

static long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void test_query_flood_does_not_overrun_deadline(void) {
    wait_for_quiet_machine("test_query_flood_does_not_overrun_deadline");
    /* A child that never reads its input and prints terminal queries: the
     * answers fill its input queue and must then be dropped, not waited for. */
    const char *argv[] = { PTY_FIXTURE, "queries", "40000", NULL };
    PtySession *s = test_pty_start(80, 24, argv);
    long t0 = mono_ms();
    ASSERT(pty_wait_for(s, "NEVER-SHOWN", 1000) == -1, "wait times out");
    long took = mono_ms() - t0;
    ASSERT(took < 1500, "wait_for returns within its deadline plus a margin");
    t0 = mono_ms();
    int r = pty_settle(s, 200);
    took = mono_ms() - t0;
    ASSERT(r == 0, "settles once the child went quiet");
    ASSERT(took < 3000, "settle is not stretched by undeliverable answers");
    pty_close(s);
}

/* A child that never stops writing: every call returns within its bound.  The
 * limits are generous ceilings; the suite alarm turns a real hang into a
 * failure. */
static PtySession *start_spewing(const char *mode) {
    const char *argv[] = { PTY_FIXTURE, mode, NULL };
    PtySession *s = test_pty_start(80, 24, argv);
    if (pty_wait_for(s, "spew-spew", 5000) != 0) {
        printf("  [FATAL] the %s fixture printed nothing\n", mode);
        exit(EXIT_FAILURE);
    }
    return s;
}

static void test_endless_output_resize_returns(void) {
    wait_for_quiet_machine("test_endless_output_resize_returns");
    PtySession *s = start_spewing("spew");
    long t0 = mono_ms();
    ASSERT(pty_drain(s) >= 0, "drain returns");
    ASSERT(mono_ms() - t0 < 2000, "drain is bounded while output flows");
    t0 = mono_ms();
    ASSERT(pty_resize(s, 100, 30) == 0, "resize succeeds");
    ASSERT(mono_ms() - t0 < 2000, "resize is bounded while output flows");
    t0 = mono_ms();
    ASSERT(pty_wait_for(s, "NEVER-SHOWN", 500) == -1, "wait times out");
    ASSERT(mono_ms() - t0 < 2500, "wait_for keeps its deadline");
    t0 = mono_ms();
    ASSERT(pty_wait_exit(s, 500) == -1, "wait_exit times out");
    ASSERT(mono_ms() - t0 < 2500, "wait_exit keeps its deadline");
    pty_close(s);
}

static void test_endless_output_close_with_grace_returns(void) {
    wait_for_quiet_machine("test_endless_output_close_with_grace_returns");
    PtySession *s = start_spewing("spew");
    pty_set_close_grace(s, 500);
    long t0 = mono_ms();
    pty_close(s);
    long took = mono_ms() - t0;
    ASSERT(took >= 500, "the grace period is given");
    ASSERT(took < 3000, "close is bounded by its grace while output flows");
}

static void test_endless_output_after_child_exit_returns(void) {
    wait_for_quiet_machine("test_endless_output_after_child_exit_returns");
    PtySession *s = start_spewing("spew-orphan");
    long t0 = mono_ms();
    ASSERT(pty_wait_exit(s, TEST_WAIT_MS) == 0, "the direct child's status is reported");
    ASSERT(mono_ms() - t0 < 3000, "wait_exit returns while a grandchild writes");
    pty_close(s);
}

static void test_settle(void) {
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    pty_send_str(s, "x\n");
    ASSERT_WAIT_FOR(s, "x", TEST_WAIT_MS);
    ASSERT(pty_settle(s, 100) == 0, "settles once output stops");
    ASSERT_SCREEN_CONTAINS(s, "x");
    pty_send_key(s, PTY_KEY_CTRL_D);
    ASSERT_EXIT_STATUS(s, 0, TEST_WAIT_MS);
    ASSERT(pty_settle(s, 50) == -1, "cannot settle a closed PTY");
    pty_close(s);
}

static void test_wait_for_child_gone(void) {
    const char *argv[] = { "echo", "only this", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT(pty_wait_for(s, "never printed", 5000) == -1,
           "text that never comes fails once the child is gone");
    ASSERT_SCREEN_CONTAINS(s, "only this");
    pty_close(s);
}

/* Builds the fixture file name: under the build tree, with the pid. */
static void linger_path(char *buf, size_t size, const char *tag) {
    snprintf(buf, size, "%s/linger-%s-%d", PTY_TEST_TMPDIR, tag, (int)getpid());
}

/* The child's 300 ms is the one clock that stays: it stands for a child on
 * its way out, and a grace period is the time pty_close() gives such a child.
 * The test does not wait on it: pty_close() returns when the child exits
 * (or the TEST_WAIT_MS ceiling passes), and only then the file is looked at. */
static void test_close_grace_lets_child_finish(void) {
    wait_for_quiet_machine("test_close_grace_lets_child_finish");
    char path[512];
    linger_path(path, sizeof(path), "grace");
    unlink(path);
    const char *argv[] = { PTY_FIXTURE, "linger", path, "300", NULL };
    PtySession *s = pty_open(40, 5);
    ASSERT(s != NULL, "pty_open");
    pty_set_close_grace(s, TEST_WAIT_MS);
    ASSERT(test_pty_run(s, argv) == 0, "pty_run");
    pty_close(s);
    struct stat st;
    int exists = stat(path, &st) == 0;
    unlink(path);
    ASSERT(exists, "with a grace period the child finished its write");
}

/* The fixture writes its file only when released through a FIFO.  The test
 * closes the session first and releases afterwards: a child that survived
 * pty_close() would take the release and write.  The positive marker that
 * ends the test is ENXIO from the open: nobody is left reading the FIFO. */
static void test_close_without_grace_terminates(void) {
    char path[512], fifo[512];
    linger_path(path, sizeof(path), "nograce");
    linger_path(fifo, sizeof(fifo), "nograce-fifo");
    unlink(path);
    unlink(fifo);
    ASSERT(mkfifo(fifo, 0600) == 0, "mkfifo");
    const char *argv[] = { PTY_FIXTURE, "await", path, fifo, NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    ASSERT_WAIT_FOR(s, "AWAIT-READY", TEST_WAIT_MS);
    pty_close(s);   /* SIGTERM right away */
    int fd = open(fifo, O_WRONLY | O_NONBLOCK);
    int err = errno;
    if (fd >= 0) {   /* the child is still there: release it, so it writes */
        ASSERT(write(fd, "x", 1) == 1, "release byte written");
        close(fd);
    }
    ASSERT(fd < 0 && err == ENXIO, "after pty_close no child reads the release FIFO");
    struct stat st;
    int exists = stat(path, &st) == 0;
    unlink(path);
    unlink(fifo);
    ASSERT(!exists, "without a grace period the child was terminated before writing");
}

static void test_trace(void) {
    const char *argv[] = { "echo", "traced", NULL };
    PtySession *s = test_pty_start(40, 5, argv);
    pty_trace_enable(1);
    ASSERT_WAIT_FOR(s, "traced", TEST_WAIT_MS);
    pty_trace_enable(0);
    pty_close(s);
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_echo),
        TEST_CASE(test_cat_interactive),
        TEST_CASE(test_missing_program_fails_at_run),
        TEST_CASE(test_wait_reports_closed_terminal),
        TEST_CASE(test_wait_reports_timeout),
        TEST_CASE(test_run_twice_is_refused),
        TEST_CASE(test_later_child_has_no_earlier_master),
        TEST_CASE(test_default_environment),
        TEST_CASE(test_setenv_override_and_unset),
        TEST_CASE(test_keys_normal_mode),
        TEST_CASE(test_keys_application_mode),
        TEST_CASE(test_cursor_position_report),
        TEST_CASE(test_resize_delivers_sigwinch),
        TEST_CASE(test_full_screen_frame),
        TEST_CASE(test_wait_region_times_out_with_report),
        TEST_CASE(test_wait_exit_status),
        TEST_CASE(test_wait_exit_drains_output),
        TEST_CASE(test_wait_exit_timeout),
        TEST_CASE(test_wait_exit_killed_by_signal),
        TEST_CASE(test_chatty_child_does_not_deadlock),
        TEST_CASE(test_large_input_does_not_deadlock),
        TEST_CASE(test_query_flood_does_not_overrun_deadline),
        TEST_CASE(test_endless_output_resize_returns),
        TEST_CASE(test_endless_output_close_with_grace_returns),
        TEST_CASE(test_endless_output_after_child_exit_returns),
        TEST_CASE(test_settle),
        TEST_CASE(test_wait_for_child_gone),
        TEST_CASE(test_close_grace_lets_child_finish),
        TEST_CASE(test_close_without_grace_terminates),
        TEST_CASE(test_close_kills_deaf_child_loudly),
        TEST_CASE(test_trace),
    };
    return test_run_suite("PTY session tests", tests,
                          sizeof(tests) / sizeof(tests[0]),
                          120, 100, argc, argv);
}
