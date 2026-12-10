/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* Minimal test runner shared by the test programs: cases, filter, alarm, assertion floor. */
#ifndef TEST_HELPERS_H
#define TEST_HELPERS_H

/**
 * @file test_helpers.h
 * @brief The project's own test runner: no external test library.
 *
 * One executable per suite, so a crash in one suite cannot take another's
 * results with it.  Each suite:
 *   - runs under an alarm, so a hang fails instead of waiting for CI;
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
#include <time.h>
#include <unistd.h>

extern int g_tests_run;
extern int g_tests_failed;

typedef struct {
    const char *name;
    void (*fn)(void);
} TestCase;

#define TEST_CASE(fn) { #fn, fn }

/** The one ceiling of a test's wait for a screen, a condition or an exit. */
#define TEST_WAIT_MS 3000

/** How often test_wait_cond() looks at its condition, in milliseconds. */
#define TEST_WAIT_POLL_MS 10

static inline long test_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/**
 * @brief Waits for a condition, not for a clock (policies/testing-model.md).
 *
 * The one waiting helper of the test programs for a condition that is not
 * on the screen (pty_wait_until() covers the screen): @p cond is asked at
 * once, then every TEST_WAIT_POLL_MS, and the wait ends the moment it holds.
 * @p timeout_ms is only a generous ceiling for a condition that never comes.
 *
 * @return 0 when the condition held, -1 when the ceiling passed first.
 */
static inline int test_wait_cond(int (*cond)(void *ctx), void *ctx, int timeout_ms) {
    long deadline = test_now_ms() + timeout_ms;
    for (;;) {
        if (cond(ctx)) return 0;
        if (test_now_ms() >= deadline) return -1;
        poll(NULL, 0, TEST_WAIT_POLL_MS);
    }
}

/* --- timing sections -------------------------------------------------------
 *
 * A test that measures time, or lives within a time budget, calls
 * wait_for_quiet_machine() first (policies/testing-model.md, "Timing tests
 * wait for the machine, they never widen the limit"). */

/** The machine is quiet while its 1-minute load is below this per processor. */
#define TEST_QUIET_LOAD_PER_CPU 1.5
/** Ceiling of all the quiet waits of one suite run together.  The timeouts of
 * tests/CMakeLists.txt and manage.sh are larger than it plus a suite's alarm. */
#define TEST_QUIET_BOUND_MS (300L * 1000L)

/** Reads the load; the parameter that makes the wait testable. */
typedef double (*TestLoadFn)(void *ctx);

/**
 * @brief Waits until @p read_load gives less than @p wanted.
 *
 * Nothing is printed when it does at once.  Otherwise one line goes to
 * @p log when the wait starts and one when it ends.
 *
 * @return 0 when quiet, -1 when @p bound_ms passed first.
 */
static inline int test_wait_quiet(const char *section, TestLoadFn read_load,
                                  void *ctx, double wanted, long bound_ms,
                                  int poll_ms, FILE *log) {
    double load = read_load(ctx);
    if (load < wanted) return 0;
    long start = test_now_ms();
    fprintf(log, "  waiting for a quiet machine before %s: load %.2f, wanted below %.2f\n",
            section, load, wanted);
    fflush(log);
    do {
        if (test_now_ms() - start >= bound_ms) {
            fprintf(log, "  machine overloaded: load %.2f, wanted below %.2f\n", load, wanted);
            return -1;
        }
        poll(NULL, 0, poll_ms);
        load = read_load(ctx);
    } while (load >= wanted);
    fprintf(log, "  quiet after %ld s: load %.2f, going on\n",
            (test_now_ms() - start) / 1000, load);
    return 0;
}

/**
 * @brief test_wait_quiet() out of a budget shared by every wait of a run.
 *
 * The time waited is taken from @p budget_ms; a spent budget leaves a busy
 * machine no wait at all.
 */
static inline int test_wait_quiet_budget(const char *section, TestLoadFn read_load,
                                         void *ctx, double wanted, long *budget_ms,
                                         int poll_ms, FILE *log) {
    long start = test_now_ms();
    int rc = test_wait_quiet(section, read_load, ctx, wanted, *budget_ms, poll_ms, log);
    long spent = test_now_ms() - start;
    *budget_ms = rc == 0 && spent < *budget_ms ? *budget_ms - spent : 0;
    return rc;
}

static inline double test_system_load(void *ctx) {
    (void)ctx;
    double load = 0;
    if (getloadavg(&load, 1) != 1) {
        printf("  [FATAL] cannot read the load average\n");
        exit(EXIT_FAILURE);
    }
    return load;
}

/** Holds a timing section back until the machine is quiet; fails the suite if never. */
static inline void wait_for_quiet_machine(const char *section) {
    static long budget_ms = TEST_QUIET_BOUND_MS;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    double wanted = TEST_QUIET_LOAD_PER_CPU * (double)(cpus > 0 ? cpus : 1);
    /* A quiet machine leaves the alarm alone: re-arming it rounds. */
    if (test_system_load(NULL) < wanted) return;
    /* The wait is not part of the suite's own time budget. */
    unsigned left = alarm(0);
    if (test_wait_quiet_budget(section, test_system_load, NULL, wanted,
                               &budget_ms, 500, stdout) != 0)
        exit(EXIT_FAILURE);
    alarm(left);
}

/* --- starting a child ------------------------------------------------------
 *
 * A PTY start is a timing section: every test starts its child here. */

/** pty_run() once the machine is quiet. */
static inline int test_pty_run(PtySession *s, const char *argv[]) {
    wait_for_quiet_machine(argv[0]);
    return pty_run(s, argv);
}

/** A new session with its child running; ends the suite if it cannot be had. */
static inline PtySession *test_pty_start(int cols, int rows, const char *argv[]) {
    PtySession *s = pty_open(cols, rows);
    if (!s) {
        printf("  [FATAL] pty_open(%d, %d) failed\n", cols, rows);
        exit(EXIT_FAILURE);
    }
    if (test_pty_run(s, argv) != 0) {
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
                                  unsigned alarm_seconds, int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : NULL;

    if (filter && strcmp(filter, "-l") == 0) {
        for (size_t i = 0; i < count; i++) printf("%s\n", tests[i].name);
        return EXIT_SUCCESS;
    }

    /* SIGALRM's default action terminates the process abnormally, which
     * CTest counts as a failure. */
    alarm(alarm_seconds);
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
        tests[i].fn();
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
