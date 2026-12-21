/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-10-03 */
/* PTY test of the example menu program. */
/**
 * @file test_tiny_menu.c
 * @brief Example PTY test, written as a consuming project would write one:
 *        it drives examples/tiny_menu.c.
 *
 *   cc -o test_tiny_menu test_tiny_menu.c $(pkg-config --cflags --libs ptytest-0.1)
 *   ./test_tiny_menu ./tiny-menu
 *
 * Built by this project's tests/CMakeLists.txt, it knows where the menu is
 * (PTY_TINY_MENU) and runs with no arguments, as every test in
 * build/tests/<category>/bin/ must.
 */

/* In this project's build the test kit runs it under its hang limit; a
 * consumer builds the file against the installed library alone. */
#ifdef PTY_TINY_MENU
#include "test_helpers.h"
#else
#include "ptytest.h"
#include "pty_assert.h"
/* A wait is for an event and has no limit of its own: longer than any hang
 * limit of the runner, which alone recognises a hang. */
#define TEST_NO_LIMIT (60 * 60 * 1000)
#endif
#include <stdlib.h>
#include <string.h>

int g_tests_run = 0;
int g_tests_failed = 0;

static const char *g_menu;

static void test_menu(void) {
    PtySession *s = pty_open(30, 8);
    ASSERT(s != NULL, "pty_open");
    const char *argv[] = { g_menu, NULL };
    ASSERT(pty_run(s, argv) == 0, "start the menu");

    /* The whole screen, cell for cell: a shifted column fails this.  Wait
     * for the exact picture, never for a clock, and not for one word of it:
     * a view is drawn in several writes. */
    const char *const first[] = {
        " Tiny menu",
        "",
        " > Open",
        "   Save",
        "   Quit",
        "",
        "Up/Down, Enter, q",
        NULL
    };
    ASSERT_WAIT_SCREEN(s, first, TEST_NO_LIMIT);

    /* Styles as a picture too: one legend character per cell. */
    static const PtyStyleKey legend[] = {
        { '.', PTY_ATTR_NONE,    PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 'B', PTY_ATTR_BOLD,    PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 'R', PTY_ATTR_REVERSE, PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 'd', PTY_ATTR_DIM,     PTY_FG_DEFAULT, PTY_BG_DEFAULT },
        { 0, 0, 0, 0 }
    };
    const char *const first_style[] = {
        "BBBBBBBBBBB.",
        "",
        ".RRRRRRRR...",
        "............",
        "............",
        "",
        "ddddddddddddddddd.",
        NULL
    };
    ASSERT_REGION_STYLE(s, PTY_REGION_FULL, first_style, legend);

    /* The menu enabled application cursor mode; pty_send_key follows it. */
    pty_send_key(s, PTY_KEY_DOWN);

    /* Only the list matters now: a region, with a label for the report.
     * Waiting for "> Save" alone would return while the menu is still being
     * redrawn, before "Quit" is back on the screen. */
    PtyRegion list = PTY_REGION(2, 0, 3, 12);
    list.label = "menu items";
    const char *const second[] = { "   Open", " > Save", "   Quit", NULL };
    ASSERT_WAIT_REGION(s, list, second, TEST_NO_LIMIT);
    const char *const second_style[] = { "............", ".RRRRRRRR...", NULL };
    ASSERT_REGION_STYLE(s, list, second_style, legend);

    pty_send_key(s, PTY_KEY_ENTER);
    /* Exit status first, then what it left on the main screen. */
    ASSERT_EXIT_STATUS(s, 0, TEST_NO_LIMIT);
    ASSERT_SCREEN_CONTAINS(s, "Selected: Save");
    ASSERT_SCREEN_NOT_CONTAINS(s, "Tiny menu");
    pty_close(s);
}

int main(int argc, char **argv) {
    /* The names and selection of the project's runner (manage.sh). */
    if (argc == 2 && strcmp(argv[1], "-l") == 0) {
        puts("test_menu");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "-x") == 0) argc = 1;
#ifdef PTY_TINY_MENU
    g_menu = argc == 2 ? argv[1] : PTY_TINY_MENU;
    if (argc > 2) {
#else
    g_menu = argv[1];
    if (argc != 2) {
#endif
        fprintf(stderr, "usage: %s PATH-TO-TINY-MENU\n", argv[0]);
        return 2;
    }
    printf("  test_menu...\n");
    test_menu();
    if (g_tests_failed)
        printf("  test_menu FAIL\n");
    else
        printf("  test_menu PASS (%d checks)\n", g_tests_run);
    printf("%d assertions, %d failed\n", g_tests_run, g_tests_failed);
    /* A floor: an early return must not look like a pass. */
    if (g_tests_run < 9) {
        printf("FAIL: only %d assertions ran\n", g_tests_run);
        return 1;
    }
    return g_tests_failed ? 1 : 0;
}
