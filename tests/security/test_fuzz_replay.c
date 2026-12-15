/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-15 */
/* PTY-59: the replay of the fuzz targets (policies/security-testing-model.md, "Security sweep"): tests/fuzz/build builds every target
 * (with the sanitizers), and every seed (tests/fuzz/seeds/TARGET/) and every stored crash input (tests/fuzz/crashes/TARGET/) ends
 * normally, without the fuzzer. */
#define _GNU_SOURCE
#include "test_helpers.h"
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#if !defined(PTY_TEST_TMPDIR) || !defined(PTY_SOURCE_DIR) || !defined(PTY_TEST_CC)
#error "PTY_TEST_TMPDIR, PTY_SOURCE_DIR and PTY_TEST_CC must be defined by the build"
#endif

int g_tests_run = 0;
int g_tests_failed = 0;

/* A check that does not return, so helpers that return a value can use it. */
#define CHECK(cond, ...) do { \
    g_tests_run++; \
    if (!(cond)) { g_tests_failed++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } \
} while (0)

extern char **environ;

/* Runs argv, waits, and returns its exit status, or 128 + the signal that ended it, or -1 when it could not run. */
static int run(char *const argv[]) {
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], NULL, NULL, argv, environ);
    if (rc != 0) { fprintf(stderr, "spawn %s: %s\n", argv[0], strerror(rc)); return -1; }
    int st;
    if (waitpid(pid, &st, 0) != pid) { perror("waitpid"); return -1; }
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static const char *const targets[] = { "fuzz_screen", "fuzz_grace" };
#define NTARGETS (sizeof targets / sizeof *targets)

static char outdir[400];

/* Runs every file of tests/fuzz/KIND/TARGET through the built target; returns the count. */
static int replay_target(const char *kind, const char *target) {
    char dir[500], prog[500], input[700];
    snprintf(dir, sizeof dir, "%s/tests/fuzz/%s/%s", PTY_SOURCE_DIR, kind, target);
    snprintf(prog, sizeof prog, "%s/%s", outdir, target);
    DIR *d = opendir(dir);
    if (!d) {
        /* crashes/ is made by the first finding */
        CHECK(errno == ENOENT && strcmp(kind, "crashes") == 0, "opendir %s: %s", dir, strerror(errno));
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(input, sizeof input, "%s/%s", dir, e->d_name);
        char *const argv[] = { prog, input, NULL };
        int rc = run(argv);
        CHECK(rc == 0, "%s on %s ended with status %d", target, input, rc);
        n++;
    }
    closedir(d);
    return n;
}

static void test_fuzz_replay(void) {
    char script[500];
    snprintf(script, sizeof script, "%s/tests/fuzz/build", PTY_SOURCE_DIR);
    CHECK(chdir(PTY_SOURCE_DIR) == 0, "chdir %s: %s", PTY_SOURCE_DIR, strerror(errno));
    CHECK(setenv("CC", PTY_TEST_CC, 1) == 0, "setenv CC");
    CHECK(setenv("FUZZ_CFLAGS", "-fsanitize=address,undefined -fno-sanitize-recover=all", 1) == 0, "setenv FUZZ_CFLAGS");
    char *const build[] = { script, outdir, NULL };
    CHECK(run(build) == 0, "tests/fuzz/build %s failed", outdir);
    for (size_t i = 0; i < NTARGETS; i++) {
        int ns = replay_target("seeds", targets[i]);
        CHECK(ns >= 2, "the target %s has %d seeds, at least 2 are needed", targets[i], ns);
        (void)replay_target("crashes", targets[i]);
    }
}

/* The replay sees a crash: a program killed by a signal is not status 0. */
static void test_replay_sees_a_crash(void) {
    char *const crash[] = { "/bin/sh", "-c", "kill -SEGV $$", NULL };
    CHECK(run(crash) == 128 + SIGSEGV, "a crashing program is not seen");
    char *const bad[] = { "/bin/sh", "-c", "exit 3", NULL };
    CHECK(run(bad) == 3, "a failing exit is not seen");
    char *const ok[] = { "/bin/sh", "-c", "exit 0", NULL };
    CHECK(run(ok) == 0, "a normal exit is not status 0");
}

int main(int argc, char **argv) {
    static const TestCase tests[] = {
        TEST_CASE(test_fuzz_replay),
        TEST_CASE(test_replay_sees_a_crash),
    };
    snprintf(outdir, sizeof outdir, "%s/fuzz-replay-%d", PTY_TEST_TMPDIR, (int)getpid());
    int rc = test_run_suite("Fuzz replay tests (PTY-59)", tests, sizeof tests / sizeof *tests, 8, 200, argc, argv);
    for (size_t i = 0; i < NTARGETS; i++) {
        char p[500];
        snprintf(p, sizeof p, "%s/%s", outdir, targets[i]);
        if (unlink(p) != 0 && errno != ENOENT) perror(p);
    }
    if (rmdir(outdir) != 0 && errno != ENOENT) perror(outdir);
    return rc;
}
