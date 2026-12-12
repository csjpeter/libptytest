/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-12 */
/* The character width port from the host's UTF-8 locale: the edge of the emulator. */
/**
 * @file pty_width.c
 * @brief The width port of the screen, implemented with wcwidth() in a
 *        UTF-8 locale of the host.
 *
 * The program under test measures its strings with the C library's
 * wcwidth() in a UTF-8 locale; using the same function is what makes the
 * emulator agree with it column for column.  A locale object is used instead
 * of setlocale() so the test process's own locale is not touched.  Which
 * locales the host has installed is the outside world: it is looked up here,
 * once per session, and the emulator gets only the port.
 */

#define _XOPEN_SOURCE 700

#include "pty_internal.h"
#include <locale.h>
#include <stdlib.h>
#include <wchar.h>

typedef struct {
    locale_t utf8;
} LocaleWidth;

static int locale_char_width(void *ctx, uint32_t cp) {
    const LocaleWidth *lw = ctx;
    locale_t old = uselocale(lw->utf8);
    int w = wcwidth((wchar_t)cp);
    uselocale(old);
    if (w < 0) return 1;   /* unassigned or control: occupy one cell */
    return w > 2 ? 2 : w;
}

static locale_t open_utf8_locale(void) {
    locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (!loc) loc = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", (locale_t)0);
    return loc;
}

int pty_width_locale_open(PtyWidthPort *port) {
    port->char_width = NULL;   /* no UTF-8 locale: the table */
    port->ctx = NULL;
    locale_t loc = open_utf8_locale();
    if (!loc) return 0;
    LocaleWidth *lw = malloc(sizeof(*lw));
    if (!lw) {
        freelocale(loc);
        return -1;
    }
    lw->utf8 = loc;
    port->char_width = locale_char_width;
    port->ctx = lw;
    return 0;
}

void pty_width_locale_close(PtyWidthPort port) {
    if (port.char_width != locale_char_width) return;
    LocaleWidth *lw = port.ctx;
    freelocale(lw->utf8);
    free(lw);
}
