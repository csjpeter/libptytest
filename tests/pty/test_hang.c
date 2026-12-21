/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-21 */
/* The test kit's one hang limit: a wait that never ends is cut, and named with its screen. */
#include "test_helpers.h"
#include <sys/wait.h>

int g_tests_run = 0;
int g_tests_failed = 0;

/* The suite under test: one test whose wait never ends by itself (cat lives
 * until killed and prints nothing). */
static void hanging_test(void) {
    const char *argv[] = { "cat", NULL };
    PtySession *s = test_pty_start(20, 3, argv);
    pty_feed(s, "ON-SCREEN", 9);
    ASSERT_WAIT_FOR(s, "never printed", TEST_NO_LIMIT);
}

static void test_hang_names_the_wait(void) {
    int p[2];
    ASSERT(pipe(p) == 0, "pipe");
    fflush(stdout);
    pid_t pid = fork();
    ASSERT(pid >= 0, "fork");
    if (pid == 0) {
        close(p[0]);
        dup2(p[1], STDOUT_FILENO);
        static const TestCase inner[] = { TEST_CASE(hanging_test) };
        /* The limit is brought forward: the signal the alarm would send is
         * sent by the alarm itself, one second from the start of the wait. */
        signal(SIGALRM, test_hang);
        g_test_name = inner[0].name;
        alarm(1);
        inner[0].fn();
        _exit(EXIT_SUCCESS);
    }
    close(p[1]);
    static char said[4096];
    size_t got = 0;
    ssize_t n;
    while (got + 1 < sizeof(said) && (n = read(p[0], said + got, sizeof(said) - 1 - got)) > 0)
        got += (size_t)n;
    close(p[0]);
    int status = 0;
    ASSERT(waitpid(pid, &status, 0) == pid, "the hung suite ended");
    ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == EXIT_FAILURE, "and failed");
    if (!strstr(said, "[HANG]")) printf("%s\n", said);
    ASSERT(strstr(said, "[HANG] hanging_test") != NULL, "the message names the test");
    ASSERT(strstr(said, "for the text \"never printed\"") != NULL, "and the event");
    ASSERT(strstr(said, "ON-SCREEN") != NULL, "and shows the screen");
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_hang_names_the_wait),
    };
    return test_run_suite("test kit hang limit", tests,
                          sizeof(tests) / sizeof(tests[0]),
                          7, argc, argv);
}
