/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-15 */
/* PTY-59: the fuzz target of the parser of PTYTEST_CLOSE_GRACE_MS (pty_parse_grace_ms in src/pty_session.c), a value of the environment.
 * Usage: fuzz_grace INPUT-FILE.  Replayed by tests/security/test_fuzz_replay.c like fuzz_screen. */

#include "fuzz_input.h"
#include "pty_internal.h"

int main(int argc, char **argv)
{
    size_t n = 0;
    char *in = fuzz_read_input(argc, argv, "fuzz_grace", &n);
    if (!in) return 2;
    int ms = 0;
    if (pty_parse_grace_ms(in, &ms) == 0 && (ms <= 0 || ms >= 600000)) return 1; /* the range is part of the contract */
    free(in);
    return 0;
}
