/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* Minimal test runner shared by the test programs: cases, filter, hang limit, assertion floor. */
#ifndef TEST_HELPERS_H
#define TEST_HELPERS_H

/**
 * @file test_helpers.h
 * @brief The project's own test runner: no external test library.
 *
 * One executable per suite, so a crash in one suite cannot take another's
 * results with it.  Each suite:
 *   - runs every test under one generous hang limit, which names the wait it
 *     ends (policies/test-strategies-model.md, pattern 3);
 *   - takes an optional filter argument to run only the tests whose name
 *     contains it, and "-l" to list them;
 *   - reports its assertion count and fails if a full run made fewer
 *     assertions than its floor, so a deleted registration line or an
 *     early return cannot pass unnoticed.
 *
 * See policies/testing-model.md.
 */

/* alarm(), setenv(), open_memstream(): POSIX, beyond plain C11. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "pty_assert.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int g_tests_run;
extern int g_tests_failed;

typedef struct {
    const char *name;
    void (*fn)(void);
} TestCase;

#define TEST_CASE(fn) { #fn, fn }

/* --- waits and the one hang limit -------------------------------------------
 *
 * A wait is for an event or a state and has no limit of its own
 * (policies/test-strategies-model.md, pattern 3).  The library's calls take a
 * time, so a test passes TEST_NO_LIMIT: longer than the hang limit, so it
 * never decides.  A test of the library's own time limit passes 0 (over at
 * once, whatever the machine) or, where the wait has to read output first,
 * TEST_LIMIT_MS, with nothing else able to end it. */

/** "No limit" for a wait: the hang limit ends a test long before it. */
#define TEST_NO_LIMIT (60 * 60 * 1000)

/** A limit that is itself under test; it alone can end the wait. */
#define TEST_LIMIT_MS 50

/** The one hang limit of a test, in seconds. */
#define TEST_HANG_S 300

/** How often test_wait_cond() looks at its condition, in milliseconds. */
#define TEST_WAIT_POLL_MS 10

/* What the running test waits for, for the message of the hang limit. */
static const char *g_test_name = "";
static const char *g_wait_what;
static const char *g_wait_file;
static int g_wait_line;
static PtySession *g_wait_session;

static inline void test_waiting(PtySession *s, const char *what, const char *file, int line) {
    g_wait_session = s;
    g_wait_file = file;
    g_wait_line = line;
    g_wait_what = what;
}

/* Ends the note of a wait; passes its result on, errno untouched. */
static inline int test_waited(int result) {
    g_wait_what = NULL;
    g_wait_session = NULL;
    return result;
}

/* The process ends here, so stdio in a signal handler costs nothing that is
 * still needed. */
static inline void test_hang(int sig) {
    (void)sig;
    printf("\n  [HANG] %s: the hang limit passed", g_test_name);
    if (g_wait_what)
        printf(" while waiting at %s:%d for %s\n", g_wait_file, g_wait_line, g_wait_what);
    else
        printf(" outside a named wait\n");
    if (g_wait_session) pty_screen_dump(g_wait_session, stdout);
    fflush(stdout);
    _exit(EXIT_FAILURE);
}

/**
 * @brief Waits for a condition, not for a clock (policies/testing-model.md).
 *
 * The one waiting helper of the test programs for a condition that is not
 * on the screen (pty_wait_until() covers the screen): @p cond is asked at
 * once, then every TEST_WAIT_POLL_MS, and the wait ends the moment it holds.
 * A condition that never comes is the hang limit's.
 */
static inline void test_wait_cond(int (*cond)(void *ctx), void *ctx) {
    while (!cond(ctx)) poll(NULL, 0, TEST_WAIT_POLL_MS);
}

#define test_wait_cond(cond, ctx) \
    (test_waiting(NULL, "the condition " #cond, __FILE__, __LINE__), \
     (test_wait_cond)(cond, ctx), (void)test_waited(0))

/* Every wait of a test names itself, also inside the ASSERT_WAIT_* macros. */
#define TEST_WAIT_(s, what, call) \
    (test_waiting(s, what, __FILE__, __LINE__), test_waited(call))
#define pty_wait_for(s, text, ms) \
    TEST_WAIT_(s, "the text " #text, (pty_wait_for)(s, text, ms))
#define pty_wait_until(s, pred, ctx, ms) \
    TEST_WAIT_(s, "the predicate " #pred, (pty_wait_until)(s, pred, ctx, ms))
#define pty_wait_exit(s, ms) \
    TEST_WAIT_(s, "the exit of the child", (pty_wait_exit)(s, ms))
#define pty_settle(s, quiet) TEST_WAIT_(s, "a quiet terminal", (pty_settle)(s, quiet))
#define pty_wait_region(s, reg, expected, ms, report, size) \
    TEST_WAIT_(s, "the region " #expected, \
               (pty_wait_region)(s, reg, expected, ms, report, size))
#define pty_wait_region_style(s, reg, expected, legend, ms, report, size) \
    TEST_WAIT_(s, "the style " #expected, \
               (pty_wait_region_style)(s, reg, expected, legend, ms, report, size))
#define pty_close(s) \
    (test_waiting(s, "pty_close to end the child", __FILE__, __LINE__), \
     (pty_close)(s), (void)test_waited(0))

/* --- starting a child ----------------------------------------------------- */

/** A new session with its child running; ends the suite if it cannot be had. */
static inline PtySession *test_pty_start(int cols, int rows, const char *argv[]) {
    PtySession *s = pty_open(cols, rows);
    if (!s) {
        printf("  [FATAL] pty_open(%d, %d) failed\n", cols, rows);
        exit(EXIT_FAILURE);
    }
    if (pty_run(s, argv) != 0) {
        printf("  [FATAL] pty_run(%s) failed: %s\n", argv[0], strerror(errno));
        exit(EXIT_FAILURE);
    }
    return s;
}

/* No argument: every test.  "TEXT": names containing it.  "-x NAME...":
 * exactly those (manage.sh's named runs). */
static inline int test_selected(const char *name, int argc, char **argv) {
    if (argc <= 1) return 1;
    if (strcmp(argv[1], "-x") != 0) return strstr(name, argv[1]) != NULL;
    for (int i = 2; i < argc; i++)
        if (strcmp(name, argv[i]) == 0) return 1;
    return 0;
}

static inline int test_run_suite(const char *suite, const TestCase *tests,
                                  size_t count, int min_assertions,
                                  int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : NULL;

    if (filter && strcmp(filter, "-l") == 0) {
        for (size_t i = 0; i < count; i++) printf("%s\n", tests[i].name);
        return EXIT_SUCCESS;
    }

    signal(SIGALRM, test_hang);
    setvbuf(stdout, NULL, _IOLBF, 0);

    printf("--- %s ---\n", suite);
    int selected = 0;
    for (size_t i = 0; i < count; i++) {
        if (!test_selected(tests[i].name, argc, argv)) continue;
        selected++;
        int failed_before = g_tests_failed;
        int run_before = g_tests_run;
        /* The start line names the test a crash or a fatal exit ends in. */
        printf("  %s...\n", tests[i].name);
        g_test_name = tests[i].name;
        alarm(TEST_HANG_S);
        tests[i].fn();
        alarm(0);
        if (g_tests_failed != failed_before)
            printf("  %s FAIL\n", tests[i].name);
        else
            printf("  %s PASS (%d checks)\n", tests[i].name, g_tests_run - run_before);
    }

    printf("\n--- Results: %s ---\n", suite);
    printf("Tests:            %d\n", selected);
    printf("Assertions run:   %d\n", g_tests_run);
    printf("Assertions failed:%d\n", g_tests_failed);

    if (filter && selected == 0) {
        printf("FAIL: no test matches \"%s\"\n", filter);
        return EXIT_FAILURE;
    }
    if (!filter && g_tests_run < min_assertions) {
        printf("FAIL: %d assertions, fewer than the floor of %d\n",
               g_tests_run, min_assertions);
        return EXIT_FAILURE;
    }
    return g_tests_failed > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

#endif /* TEST_HELPERS_H */
