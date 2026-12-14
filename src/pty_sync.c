/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* Reading the PTY output and every wait: a condition and a deadline. */
/**
 * @file pty_sync.c
 * @brief PTY output reading and synchronisation (poll + deadline).
 *
 * Every wait in this file is a wait for a condition with a deadline, never
 * a fixed sleep: see policies/testing-model.md, "Wait for a condition, not
 * for a clock".
 */

#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700

#include "pty_internal.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/** Upper bound on pty_settle(), whatever the quiet period. */
#define PTY_SETTLE_LIMIT_MS 30000

/* ── Time helpers ────────────────────────────────────────────────────── */

long pty_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* ── Read and feed ───────────────────────────────────────────────────── */

static int g_trace_active = 0;
void pty_trace_enable(int on) { g_trace_active = on; }

static void trace(const char *buf, size_t n) {
    printf("  [TRACE %zu bytes]:", n);
    for (size_t i = 0; i < n && i < 120; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == 0x1B) printf(" ESC");
        else if (c < 0x20 || c > 0x7E) printf(" %02X", c);
        else printf(" %c", c);
    }
    printf("\n");
    fflush(stdout);
}

void pty_feed(PtySession *s, const char *data, size_t len) {
    if (!s || !s->screen || !data) return;
    pty_screen_feed(s->screen, data, len);
    pty_flush_responses(s);
}

int pty_read_and_feed(PtySession *s) {
    char buf[8192];
    ssize_t n;
    do {
        n = read(s->master_fd, buf, sizeof(buf));
    } while (n < 0 && errno == EINTR);
    if (n > 0) {
        if (g_trace_active) trace(buf, (size_t)n);
        pty_feed(s, buf, (size_t)n);
        return (int)n;
    }
    /* -2 distinguishes "nothing yet" from EIO/EOF (the slave side closed). */
    if (n < 0 && errno == EAGAIN) return -2;
    return 0;
}

/* How long pty_drain() waits for data the kernel has not delivered yet. */
#define PTY_DRAIN_LATE_MS 15
/* Ceiling on one pty_drain() while output keeps flowing: a child that never
 * stops writing must not keep the caller.  Far more than emptying what a PTY
 * can have buffered takes. */
#define PTY_DRAIN_LIMIT_MS 100

int pty_drain(PtySession *s) {
    if (!s || s->master_fd < 0) return 0;
    int total = 0;
    /* Nothing right now (EAGAIN) may still mean data on its way: the kernel
     * can need a moment to deliver buffered PTY data after the slave side
     * closes (POLLHUP race on a non-blocking master).  Poll for it with a
     * short deadline instead of fixed pauses: the wait ends the moment data
     * arrives, or at EOF/EIO. */
    long start = pty_now_ms();
    long deadline = start + PTY_DRAIN_LATE_MS;
    for (;;) {
        int n = pty_read_and_feed(s);
        long now = pty_now_ms();
        if (n > 0) {
            total += n;
            if (now - start >= PTY_DRAIN_LIMIT_MS) return total;
            continue;
        }
        /* EIO/EOF: slave closed and buffer empty; data read: done. */
        PtyPump look = n == -2 ? PTY_PUMP_IDLE : PTY_PUMP_CLOSED;
        if (pty_wait_next(now, deadline, look, total > 0) != PTY_WAIT_GO_ON) return total;
        struct pollfd pfd = { .fd = s->master_fd, .events = POLLIN };
        int r = poll(&pfd, 1, (int)(deadline - now));
        if (r < 0 && errno != EINTR) return total;
        /* POLLHUP without POLLIN returns at once and says nothing about
         * late data: look again in 1 ms steps instead of spinning. */
        if (r > 0 && !(pfd.revents & POLLIN)) poll(NULL, 0, 1);
    }
}

/* Waits up to @p timeout_ms for output and processes it.  An interrupted
 * wait counts as data: the caller looks at its condition again. */
static PtyPump pump(PtySession *s, int timeout_ms) {
    struct pollfd pfd = { .fd = s->master_fd, .events = POLLIN };
    int ret = poll(&pfd, 1, timeout_ms);
    if (ret == 0) return PTY_PUMP_IDLE;
    if (ret < 0) return errno == EINTR ? PTY_PUMP_DATA : PTY_PUMP_CLOSED;
    if (pfd.revents & POLLIN) {
        int n = pty_read_and_feed(s);
        return n > 0 || n == -2 ? PTY_PUMP_DATA : PTY_PUMP_CLOSED;
    }
    /* POLLHUP/POLLERR without POLLIN: pick up anything still buffered. */
    return pty_drain(s) > 0 ? PTY_PUMP_DATA : PTY_PUMP_CLOSED;
}

/* ── Synchronisation ─────────────────────────────────────────────────── */

/* The child is gone; one more drain in case the kernel delivered data after
 * the hangup.  The pause stays: after POLLHUP no event announces late data,
 * so a poll() would return at once and there is no condition to wait on. */
static int late_output_matches(PtySession *s, PtyPredicate pred, void *ctx) {
    usleep(10000);
    pty_drain(s);
    return pred(s, ctx);
}

int pty_wait_until(PtySession *s, PtyPredicate pred, void *ctx, int timeout_ms) {
    if (!s || !pred) {
        errno = EINVAL;
        return -1;
    }
    long deadline = pty_now_ms() + timeout_ms;
    PtyPump look = s->master_fd < 0 ? PTY_PUMP_CLOSED : PTY_PUMP_DATA;
    int matched = pred(s, ctx);
    for (;;) {
        long now = pty_now_ms();
        PtyWaitStep step = pty_wait_next(now, deadline, look, matched);
        if (step == PTY_WAIT_GO_ON) {
            look = pump(s, (int)(deadline - now));
            matched = pred(s, ctx);
            continue;
        }
        if (step == PTY_WAIT_CLOSED && s->master_fd >= 0 &&
            late_output_matches(s, pred, ctx))
            step = PTY_WAIT_MATCHED;
        if (step == PTY_WAIT_MATCHED) return 0;
        errno = pty_wait_errno(step);
        return -1;
    }
}

static int contains_pred(PtySession *s, void *ctx) {
    return pty_screen_contains(s, (const char *)ctx);
}

int pty_wait_for(PtySession *s, const char *text, int timeout_ms) {
    if (!text) {
        errno = EINVAL;
        return -1;
    }
    return pty_wait_until(s, contains_pred, (void *)text, timeout_ms);
}

int pty_wait_exit(PtySession *s, int timeout_ms) {
    if (!s || s->child_pidfd < 0) {
        errno = s ? ECHILD : EINVAL;
        return -1;
    }

    long deadline = pty_now_ms() + timeout_ms;
    int hung_up = s->master_fd < 0;

    for (;;) {
        int code = -1;
        /* Through the pidfd: a child reaped by someone else (ECHILD) is
         * released, and a process that took over its pid is never reaped. */
        int r = pty_child_reap(s, 0, &code);
        if (r < 0) return -1;   /* errno ECHILD: someone else reaped it */
        long now = pty_now_ms();
        /* A closed PTY does not end this wait: the child may still run. */
        PtyWaitStep step = pty_wait_next(now, deadline, PTY_PUMP_IDLE, r == 1);
        if (step == PTY_WAIT_MATCHED) {
            pty_drain(s);   /* pick up whatever it printed on the way out */
            if (code < 0) errno = ECANCELED;   /* killed: pty_exit_signal() */
            return code;
        }
        if (step != PTY_WAIT_GO_ON) {
            errno = pty_wait_errno(step);
            return -1;
        }
        /* Wait in slices: the child exiting does not wake poll() on the
         * master in every case, so the exit has to be re-checked. */
        int slice = deadline - now > 20 ? 20 : (int)(deadline - now);
        if (hung_up) {
            usleep((useconds_t)slice * 1000);
        } else if (pump(s, slice) == PTY_PUMP_CLOSED) {
            hung_up = 1;
        }
    }
}

int pty_exit_signal(PtySession *s) {
    return s ? s->exit_signal : 0;
}

int pty_settle(PtySession *s, int quiet_ms) {
    if (!s || s->master_fd < 0) {
        errno = s ? EPIPE : EINVAL;   /* no child: nothing will ever settle */
        return -1;
    }
    /* A child that never stops writing must fail the wait, not hang it. */
    long deadline = pty_now_ms() + PTY_SETTLE_LIMIT_MS;
    for (;;) {
        PtyPump look = pump(s, quiet_ms);
        /* Settled: a whole quiet period passed with nothing to read. */
        PtyWaitStep step = pty_wait_next(pty_now_ms(), deadline, look,
                                         look == PTY_PUMP_IDLE);
        if (step == PTY_WAIT_MATCHED) return 0;
        if (step != PTY_WAIT_GO_ON) {
            errno = pty_wait_errno(step);
            return -1;
        }
    }
}
