/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-13 */
/* The session's child held by a pidfd: a reused pid is never signalled or reaped. */
/**
 * @file pty_child.c
 * @brief The session's child, held by a process file descriptor.
 *
 * A pid names a process only until it is reaped.  When the test process
 * ignores SIGCHLD the kernel reaps the child itself, and a reaper of the
 * test's own (waitpid(-1)) does the same; from then on the number may belong
 * to any other process.  A pidfd keeps naming the process it was opened for:
 * a signal through it reaches that process or fails with ESRCH, and
 * waitid(P_PIDFD) reaps that process or fails with ECHILD.  Every signal and
 * every wait of the session goes through here; nothing else uses the pid.
 *
 * Linux only (pidfd_open() 5.3, waitid(P_PIDFD) 5.4); see docs/portability.md.
 */

#define _GNU_SOURCE

#include "pty_internal.h"
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <sys/pidfd.h>
#include <sys/wait.h>

int pty_child_hold(PtySession *s, pid_t pid) {
    int fd = pidfd_open(pid, 0);   /* always close-on-exec */
    if (fd < 0) return -1;
    s->child_pid = pid;
    s->child_pidfd = fd;
    s->exit_signal = 0;
    return 0;
}

void pty_child_release(PtySession *s) {
    if (s->child_pidfd >= 0) close(s->child_pidfd);
    s->child_pidfd = -1;
    s->child_pid = -1;
}

int pty_child_signal(PtySession *s, int sig) {
    if (s->child_pidfd < 0) {
        errno = ESRCH;
        return -1;
    }
    return pidfd_send_signal(s->child_pidfd, sig, NULL, 0) == 0 ? 0 : -1;
}

int pty_child_reap(PtySession *s, int block, int *exit_code) {
    if (s->child_pidfd < 0) {
        errno = ECHILD;
        return -1;
    }
    siginfo_t info;
    int r;
    do {
        memset(&info, 0, sizeof(info));
        r = waitid((idtype_t)P_PIDFD, (id_t)s->child_pidfd, &info,
                   WEXITED | (block ? 0 : WNOHANG));
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        /* ECHILD: reaped by someone else (SIGCHLD ignored, a waitpid(-1)
         * of the test).  The child is gone either way: let it go. */
        int e = errno;
        pty_child_release(s);
        errno = e;
        return -1;
    }
    if (info.si_pid == 0) return 0;   /* WNOHANG, still running */
    if (exit_code) *exit_code = info.si_code == CLD_EXITED ? info.si_status : -1;
    s->exit_signal = info.si_code == CLD_EXITED ? 0 : info.si_status;
    pty_child_release(s);
    return 1;
}
