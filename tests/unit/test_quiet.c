/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-03 */
/* Unit tests of the test kit's wait for a quiet machine, with a scripted load. */
#include "test_helpers.h"

int g_tests_run = 0;
int g_tests_failed = 0;

/* The load: busy for the first *ctx reads, quiet afterwards. */
static double scripted(void *ctx) {
    int *busy = ctx;
    if (*busy <= 0) return 0.5;
    (*busy)--;
    return 9.0;
}

/* Runs the wait with its log in buf. */
static int run(int busy, long bound_ms, char *buf, size_t size) {
    memset(buf, 0, size);
    FILE *log = fmemopen(buf, size - 1, "w");
    if (!log) return -2;
    int rc = test_wait_quiet("sec", scripted, &busy, 2.0, bound_ms, 1, log);
    fclose(log);
    return rc;
}

static void test_quiet_at_once_says_nothing(void) {
    char log[512];
    ASSERT(run(0, 1000, log, sizeof(log)) == 0, "quiet machine: go on");
    ASSERT(log[0] == '\0', "no wait, no line");
}

static void test_busy_then_quiet_writes_both_lines(void) {
    char log[512];
    ASSERT(run(3, 60000, log, sizeof(log)) == 0, "goes on once the load fell");
    ASSERT(strstr(log, "waiting for a quiet machine before sec: load 9.00, wanted below 2.00") != NULL,
           "start line");
    ASSERT(strstr(log, "s: load 0.50, going on") != NULL, "end line");
}

static void test_never_quiet_fails_with_the_load(void) {
    char log[512];
    ASSERT(run(1000000, 20, log, sizeof(log)) == -1, "the bound ends the wait");
    ASSERT(strstr(log, "machine overloaded: load 9.00, wanted below 2.00") != NULL,
           "message with the observed load");
}

static void test_waits_share_one_budget(void) {
    char log[512] = { 0 };
    FILE *out = fmemopen(log, sizeof(log) - 1, "w");
    ASSERT(out != NULL, "fmemopen");
    long budget = 60000;
    int busy = 3;
    ASSERT(test_wait_quiet_budget("one", scripted, &busy, 2.0, &budget, 1, out) == 0,
           "goes on once the load fell");
    ASSERT(budget < 60000 && budget > 0, "the time waited is taken from the budget");
    budget = 20;
    busy = 1000000;
    ASSERT(test_wait_quiet_budget("two", scripted, &busy, 2.0, &budget, 1, out) == -1,
           "the rest of the budget ends the wait");
    ASSERT(budget == 0, "nothing is left");
    busy = 1;
    ASSERT(test_wait_quiet_budget("three", scripted, &busy, 2.0, &budget, 1, out) == -1,
           "a spent budget gives a busy machine no new wait");
    busy = 0;
    ASSERT(test_wait_quiet_budget("four", scripted, &busy, 2.0, &budget, 1, out) == 0,
           "a quiet machine still goes on");
    fclose(out);
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_quiet_at_once_says_nothing),
        TEST_CASE(test_busy_then_quiet_writes_both_lines),
        TEST_CASE(test_never_quiet_fails_with_the_load),
        TEST_CASE(test_waits_share_one_budget),
    };
    return test_run_suite("quiet machine wait", tests,
                          sizeof(tests) / sizeof(tests[0]),
                          14, 30, argc, argv);
}
