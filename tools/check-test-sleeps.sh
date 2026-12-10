#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-12-03
# Fails on a sleep or a settle wait in test code outside the wait helper.
#
# policies/testing-model.md, "The wait helper is the only place that sleeps".
# Looked for: sleep, usleep, nanosleep, clock_nanosleep and poll(NULL calls
# in tests/ (C), pty_settle() calls there (a wait for silence, not for a
# condition; only its own tests use it), and the sleep command in tests/ and
# tools/ (shell).  The allow-list names
# every site that stays, with how many lines it may have and why.
#
# Usage: check-test-sleeps.sh [--self-test | <project-dir>]
set -euo pipefail

SELF="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
ROOT="$(cd "$(dirname "$SELF")/.." && pwd)"

# file|lines|reason
ALLOW='tests/common/test_helpers.h|2|the wait helper: the poll interval of its two waits
tests/pty/pty_fixture.c|2|the fixture child own behaviour, not a wait of a test
tests/pty/test_session.c|3|the tests of pty_settle itself
tests/unit/test_inspect.c|1|pty_settle without a child is refused
tools/check-result.sh|1|a fake hung suite, cut by the suite timeout'

# check <dir>: prints the offending files; fails if there is one.
check() {
    local dir="$1" f rel n allowed line bad=0 hits
    while IFS= read -r f; do
        rel="${f#"$dir/"}"
        [ "$rel" != tools/check-test-sleeps.sh ] || continue
        case "$rel" in
            *.c|*.h) hits="$(awk '/(^|[^A-Za-z0-9_])(sleep|usleep|nanosleep|clock_nanosleep|pty_settle)[ \t]*\(|poll[ \t]*\([ \t]*NULL/ { print FNR ": " $0 }' "$f")" ;;
            *) hits="$(awk '/(^[ \t]*|[;&|][ \t]*)sleep[ \t]/ { print FNR ": " $0 }' "$f")" ;;
        esac
        [ -n "$hits" ] || continue
        n="$(wc -l <<< "$hits")"
        allowed="$(awk -F'|' -v f="$rel" '$1 == f { print $2 }' <<< "$ALLOW")"
        if [ "$n" -gt "${allowed:-0}" ]; then
            echo "check-test-sleeps: FAIL: $rel: $n sleeping line(s), ${allowed:-0} allowed:"
            while IFS= read -r line; do echo "  $rel:$line"; done <<< "$hits"
            bad=1
        fi
    done < <(find "$dir/tests" "$dir/tools" -type f \( -name '*.c' -o -name '*.h' -o -name '*.sh' \) | sort)
    return "$bad"
}

self_test() {
    local base="$ROOT/build/_selftest" work fails=0 planted
    work="$base/sleeps-$$"
    mkdir -p "$work/tests/pty" "$work/tools"
    echo 'int x; /* no wait */ void f(void) { pty_sleepless(); }' > "$work/tests/pty/a.c"
    check "$work" > "$work/out" || { echo "self-test: a clean tree failed"; fails=1; }
    for planted in 'usleep(10);' 'sleep (1);' 'nanosleep(&t, NULL);' 'poll(NULL, 0, 5);' 'pty_settle(s, 100);'; do
        echo "void f(void) { $planted }" > "$work/tests/pty/a.c"
        if check "$work" > "$work/out"; then echo "self-test: planted '$planted' passed"; fails=1; fi
    done
    echo 'int x;' > "$work/tests/pty/a.c"
    printf 'x=1; %s 2\n' sleep > "$work/tools/b.sh"
    if check "$work" > "$work/out"; then echo "self-test: a planted shell wait passed"; fails=1; fi
    ( cd "$base" && rm -rf "sleeps-$$" )
    [ "$fails" -eq 0 ] && echo "check-test-sleeps self-test: ok"
    return "$fails"
}

case "${1:-}" in
    --self-test) self_test ;;
    *) check "${1:-$ROOT}"
       echo "check-test-sleeps: ok" ;;
esac
