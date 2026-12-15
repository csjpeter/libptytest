/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-15 */
/* PTY-59: the fuzz target of the terminal emulator (src/pty_screen.c), which parses the byte stream a child writes to its terminal.
 * Usage: fuzz_screen INPUT-FILE.  The security sweep runs it under afl++; gate 1 replays tests/fuzz/seeds/fuzz_screen/ and the stored
 * crash inputs of tests/fuzz/crashes/fuzz_screen/ (tests/security/test_fuzz_replay.c). */

#include "fuzz_input.h"
#include "pty_internal.h"

int main(int argc, char **argv)
{
    size_t n = 0;
    char *in = fuzz_read_input(argc, argv, "fuzz_screen", &n);
    if (!in) return 2;
    PtyWidthPort port = { NULL, NULL };
    PtyScreen *scr = pty_screen_new(40, 12, port);
    if (!scr) { free(in); return 2; }
    /* the stream in two pieces, so a sequence split between reads is parsed too, and a resize in the middle */
    size_t half = n / 2;
    pty_screen_feed(scr, in, half);
    (void)pty_screen_resize(scr, 17, 5);
    pty_screen_feed(scr, in + half, n - half);
    (void)pty_screen_resize(scr, 80, 24);
    pty_screen_feed(scr, in, n);
    for (int r = 0; r < scr->rows; r++)
        for (int c = 0; c < scr->cols; c++)
            (void)pty_screen_cell(scr, r, c);
    pty_screen_free(scr);
    free(in);
    return 0;
}
