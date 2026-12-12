/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-12 */
/* The decision of every wait loop: go on, matched, timed out or closed, from explicit inputs. */
/**
 * @file pty_wait.c
 * @brief pty_wait_next(): what a wait does after one look, and why.
 *
 * Every wait of the library (pty_sync.c, pty_session.c) loops over "look,
 * then decide".  The decision is here, once, as a function of the facts and
 * the time; the loops only gather the facts and act on the answer.  It reads
 * no clock: the caller passes the time it read.
 */

#include "pty_internal.h"
#include <errno.h>

PtyWaitStep pty_wait_next(long now_ms, long deadline_ms, PtyPump pump, int matched) {
    if (matched) return PTY_WAIT_MATCHED;
    if (pump == PTY_PUMP_CLOSED) return PTY_WAIT_CLOSED;
    if (now_ms >= deadline_ms) return PTY_WAIT_TIMED_OUT;
    return PTY_WAIT_GO_ON;
}

int pty_wait_errno(PtyWaitStep step) {
    switch (step) {
    case PTY_WAIT_TIMED_OUT: return ETIMEDOUT;
    case PTY_WAIT_CLOSED:    return EPIPE;
    case PTY_WAIT_MATCHED:
    case PTY_WAIT_GO_ON:     return 0;
    }
    return 0;
}
