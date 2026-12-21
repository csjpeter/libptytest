/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-12 */
/* Unit tests of the decision of every wait loop, pty_wait_next(), by a table and with no PTY. */
/**
 * @file test_wait.c
 * @brief The decision of a wait is a pure function: the facts and the time
 *        in, what to do and why out.  No clock, no PTY, no child.
 */

#include "test_helpers.h"
#include "pty_internal.h"

int g_tests_run = 0;
int g_tests_failed = 0;

static const char *step_name(PtyWaitStep step) {
    switch (step) {
    case PTY_WAIT_GO_ON:     return "go on";
    case PTY_WAIT_MATCHED:   return "matched";
    case PTY_WAIT_TIMED_OUT: return "timed out";
    case PTY_WAIT_CLOSED:    return "closed";
    }
    return "?";
}

static void test_wait_next_table(void) {
    static const struct {
        long now, deadline;
        PtyPump pump;
        int matched;
        PtyWaitStep step;
    } cases[] = {
        { 100, 200, PTY_PUMP_DATA,   0, PTY_WAIT_GO_ON },
        { 100, 200, PTY_PUMP_IDLE,   0, PTY_WAIT_GO_ON },
        { 199, 200, PTY_PUMP_IDLE,   0, PTY_WAIT_GO_ON },
        { 200, 200, PTY_PUMP_IDLE,   0, PTY_WAIT_TIMED_OUT },   /* the deadline itself */
        { 250, 200, PTY_PUMP_DATA,   0, PTY_WAIT_TIMED_OUT },
        { 100, 200, PTY_PUMP_CLOSED, 0, PTY_WAIT_CLOSED },
        { 250, 200, PTY_PUMP_CLOSED, 0, PTY_WAIT_CLOSED },      /* a hang-up is not a slow child */
        { 100, 200, PTY_PUMP_DATA,   1, PTY_WAIT_MATCHED },
        { 250, 200, PTY_PUMP_IDLE,   1, PTY_WAIT_MATCHED },     /* matched wins over late */
        { 100, 200, PTY_PUMP_CLOSED, 1, PTY_WAIT_MATCHED },     /* and over closed */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        PtyWaitStep got = pty_wait_next(cases[i].now, cases[i].deadline,
                                        cases[i].pump, cases[i].matched);
        if (got != cases[i].step)
            printf("  case %zu: now %ld deadline %ld pump %d matched %d: %s, expected %s\n",
                   i, cases[i].now, cases[i].deadline, (int)cases[i].pump,
                   cases[i].matched, step_name(got), step_name(cases[i].step));
        ASSERT(got == cases[i].step, "the step of the table");
    }
}

static void test_wait_errno(void) {
    ASSERT(pty_wait_errno(PTY_WAIT_TIMED_OUT) == ETIMEDOUT, "timed out: ETIMEDOUT");
    ASSERT(pty_wait_errno(PTY_WAIT_CLOSED) == EPIPE, "closed: EPIPE");
    ASSERT(pty_wait_errno(PTY_WAIT_MATCHED) == 0, "matched: no error");
    ASSERT(pty_wait_errno(PTY_WAIT_GO_ON) == 0, "go on: no error");
}

/* A session with no child has a closed terminal: the wait says so at once,
 * and does not wait out its time. */
static void test_wait_without_child_is_closed(void) {
    PtySession *s = pty_open(10, 2);
    ASSERT(s != NULL, "pty_open");
    errno = 0;
    int rc = pty_wait_for(s, "never", TEST_NO_LIMIT);
    int e = errno;
    pty_close(s);
    ASSERT(rc == -1, "nothing to wait for");
    ASSERT(e == EPIPE, "the reason is the closed terminal, not the time");
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_wait_next_table),
        TEST_CASE(test_wait_errno),
        TEST_CASE(test_wait_without_child_is_closed),
    };
    return test_run_suite("wait decision unit tests", tests,
                          sizeof(tests) / sizeof(tests[0]),
                          16, argc, argv);
}
