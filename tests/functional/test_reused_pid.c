/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-13 */
/* Regression (PTY-57): a session never signals or reaps a process that took over its child's pid. */
/**
 * @file test_reused_pid.c
 * @brief The session's child is reaped by the kernel (SIGCHLD ignored) and
 *        its pid is handed to an unrelated child of the test; pty_close(),
 *        pty_signal() and pty_wait_exit() must leave that process alone.
 *
 * The suite runs in a user and pid namespace of its own, where it may write
 * /proc/sys/kernel/ns_last_pid and so choose the pid of its next fork instead
 * of waiting for the pid counter to wrap.  It fails, and never skips, when it
 * cannot make the namespace.
 */

#define _GNU_SOURCE

#include "test_helpers.h"
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

int g_tests_run = 0;
int g_tests_failed = 0;

/* ── The namespace ───────────────────────────────────────────────────── */

static int write_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    ssize_t w = write(fd, text, len);
    int e = errno;
    close(fd);
    errno = e;
    return w == (ssize_t)len ? 0 : -1;
}

/* The exit status of @p pid as an exit code of ours. */
static int status_of(pid_t pid) {
    int status;
    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return EXIT_FAILURE;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    printf("  [FATAL] the suite process died of signal %d\n", WTERMSIG(status));
    return EXIT_FAILURE;
}

/* Ends the calling process of the chain with a message: the helpers end by
 * _exit(), so no exit-time check of the sanitizers runs in a namespace whose
 * /proc does not show them. */
static void chain_fail(const char *what) {
    printf("  [FATAL] %s: %s\n", what, strerror(errno));
    fflush(stdout);
    _exit(EXIT_FAILURE);
}

/* Returns only in the process that runs the suite, the last of the chain
 *   test -> owner of the user and pid namespace -> init of the pid namespace
 *   -> suite.
 * The test itself keeps its namespaces and waits; the owner enters a user and
 * a pid namespace (its children are in the pid namespace); the init mounts a
 * /proc of the new namespace in a mount namespace of its own, so that
 * ns_last_pid is writable and /proc/self is the suite.  The suite is not the
 * init: an init ignores the signals it has no handler for, the suite's alarm
 * included.  Each process exits with the status of the next. */
static void enter_pid_namespace(void) {
    char map[64];
    int uid = (int)getuid(), gid = (int)getgid();
    fflush(stdout);
    pid_t owner = fork();
    if (owner < 0) {
        printf("  [FATAL] fork: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }
    if (owner > 0) exit(status_of(owner));

    if (unshare(CLONE_NEWUSER | CLONE_NEWPID) != 0)
        chain_fail("unshare(CLONE_NEWUSER | CLONE_NEWPID)");
    snprintf(map, sizeof(map), "0 %d 1\n", uid);
    if (write_file("/proc/self/uid_map", map) != 0) chain_fail("uid_map");
    if (write_file("/proc/self/setgroups", "deny") != 0) chain_fail("setgroups");
    snprintf(map, sizeof(map), "0 %d 1\n", gid);
    if (write_file("/proc/self/gid_map", map) != 0) chain_fail("gid_map");
    pid_t init = fork();
    if (init < 0) chain_fail("fork of the namespace init");
    if (init > 0) _exit(status_of(init));

    if (unshare(CLONE_NEWNS) != 0) chain_fail("unshare(CLONE_NEWNS)");
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0)
        chain_fail("making the mounts private");
    if (mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) != 0)
        chain_fail("mounting /proc of the new pid namespace");
    pid_t suite = fork();
    if (suite < 0) chain_fail("fork of the suite");
    if (suite > 0) _exit(status_of(suite));
}

/* The next fork of this namespace gets @p pid. */
static int next_pid_is(pid_t pid) {
    char text[32];
    snprintf(text, sizeof(text), "%d", (int)pid - 1);
    if (write_file("/proc/sys/kernel/ns_last_pid", text) != 0) {
        printf("  [INFO] ns_last_pid: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

static pid_t last_pid(void) {
    FILE *f = fopen("/proc/sys/kernel/ns_last_pid", "r");
    if (!f) return -1;
    int p = -1;
    if (fscanf(f, "%d", &p) != 1) p = -1;
    fclose(f);
    return (pid_t)p;
}

/* ── The scene ───────────────────────────────────────────────────────── */

typedef struct {
    PtySession *s;
    pid_t old;      /* the session child's pid, now the victim's */
    pid_t victim;
    int report;     /* read end: one byte per signal the victim got */
    int ready;      /* 1 once the scene stands; a failed ASSERT returns before */
} Scene;

static int pid_gone(void *ctx) {
    return kill(*(pid_t *)ctx, 0) != 0 && errno == ESRCH;
}

/* The victim: a fake server the test started.  Mode 's' writes the number of
 * every signal it gets, as one byte, and exits 0 after SIGRTMIN (sent by the
 * test last; a pending SIGTERM is taken before it, the lower number first).
 * Mode 'x' exits 42 at once.  It is forked with both signals blocked
 * (victim_signals()), so none comes before its sigwait() can take it. */
static void victim_signals(sigset_t *set) {
    sigemptyset(set);
    sigaddset(set, SIGTERM);
    sigaddset(set, SIGRTMIN);
}

static void victim_main(char mode, int report) {
    if (mode == 'x') _exit(42);
    sigset_t set;
    victim_signals(&set);
    for (;;) {
        int sig = 0;
        if (sigwait(&set, &sig) != 0) _exit(3);
        unsigned char b = (unsigned char)sig;
        if (write(report, &b, 1) != 1) _exit(3);
        if (sig == SIGRTMIN) _exit(0);
    }
}

/* A session whose child the kernel has reaped, and an unrelated child of the
 * test holding its pid.  sc->ready is 1 when it stands (ASSERT returns at
 * its first failure). */
static void set_scene(Scene *sc, char mode) {
    memset(sc, 0, sizeof(*sc));
    sc->report = -1;
    /* A test runner that wants no zombies: the kernel reaps the children. */
    signal(SIGCHLD, SIG_IGN);
    sc->s = pty_open(80, 24);
    ASSERT(sc->s != NULL, "pty_open");
    const char *argv[] = { "true", NULL };
    ASSERT(next_pid_is(300) == 0, "the next pid can be chosen");
    int r = test_pty_run(sc->s, argv);
    ASSERT(r == 0, "pty_run(true)");
    sc->old = last_pid();   /* pty_run's fork is the last one */
    ASSERT(test_wait_cond(pid_gone, &sc->old, TEST_WAIT_MS) == 0,
           "the session's child is reaped by the kernel");
    signal(SIGCHLD, SIG_DFL);   /* the victim is waited for by the test */

    int p[2];
    ASSERT(pipe(p) == 0, "the victim's report pipe");
    ASSERT(next_pid_is(sc->old) == 0, "the old pid is the next one");
    fflush(stdout);
    sigset_t set, old_mask;
    victim_signals(&set);
    sigprocmask(SIG_BLOCK, &set, &old_mask);
    sc->victim = fork();
    if (sc->victim == 0) {
        close(p[0]);
        victim_main(mode, p[1]);
    }
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    close(p[1]);
    sc->report = p[0];
    ASSERT(sc->victim == sc->old, "the unrelated process has the old pid");
    if (mode == 'x') {
        /* Exited, not reaped: a zombie any waitpid(pid) would take. */
        siginfo_t info;
        memset(&info, 0, sizeof(info));
        ASSERT(waitid(P_PID, (id_t)sc->victim, &info, WEXITED | WNOWAIT) == 0,
               "the victim has exited and is left unreaped");
    }
    sc->ready = 1;
}

/* Ends the victim with SIGRTMIN (mode 's') and checks it is still the test's
 * child, signalled by no one else: the report holds SIGRTMIN alone. */
static void check_victim_untouched(Scene *sc) {
    if (kill(sc->victim, SIGRTMIN) != 0)
        printf("  [INFO] kill(victim, SIGRTMIN): %s\n", strerror(errno));
    int status = 0;
    pid_t r = waitpid(sc->victim, &status, 0);
    ASSERT(r == sc->victim, "the victim is still the test's own child to reap");
    ASSERT(r == sc->victim && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "the victim ended by itself after SIGRTMIN");
    unsigned char got[8];
    ssize_t n = read(sc->report, got, sizeof(got));
    ASSERT(n == 1 && got[0] == (unsigned char)SIGRTMIN,
           "the victim got SIGRTMIN and no other signal");
    if (n > 0 && got[0] != (unsigned char)SIGRTMIN)
        printf("  [INFO] the victim got signal %d first\n", got[0]);
    close(sc->report);
}

/* pty_close: the kernel reaped the child, its pid is another process's. */
static void test_close_spares_reused_pid(void) {
    Scene sc;
    set_scene(&sc, 's');
    if (!sc.ready) return;
    pty_close(sc.s);
    check_victim_untouched(&sc);
}

/* pty_signal: no child is left to signal; the new owner of the pid gets nothing. */
static void test_signal_spares_reused_pid(void) {
    Scene sc;
    set_scene(&sc, 's');
    if (!sc.ready) return;
    errno = 0;
    int r = pty_signal(sc.s, SIGTERM);
    ASSERT(r == -1, "pty_signal() fails: the child is gone");
    check_victim_untouched(&sc);
    pty_close(sc.s);
}

/* pty_wait_exit: the victim's exit is not taken for the child's. */
static void test_wait_exit_spares_reused_pid(void) {
    Scene sc;
    set_scene(&sc, 'x');
    if (!sc.ready) return;
    int code = pty_wait_exit(sc.s, TEST_WAIT_MS);
    ASSERT(code == -1, "pty_wait_exit() does not report the victim's exit status");
    int status = 0;
    pid_t r = waitpid(sc.victim, &status, 0);
    ASSERT(r == sc.victim && WIFEXITED(status) && WEXITSTATUS(status) == 42,
           "the victim's exit status is left to the test");
    close(sc.report);
    pty_close(sc.s);
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_close_spares_reused_pid),
        TEST_CASE(test_signal_spares_reused_pid),
        TEST_CASE(test_wait_exit_spares_reused_pid),
    };
    if (!(argc > 1 && strcmp(argv[1], "-l") == 0)) enter_pid_namespace();
    return test_run_suite("Reused pid tests (PTY-57)", tests,
                          sizeof(tests) / sizeof(tests[0]),
                          16, 100, argc, argv);
}
