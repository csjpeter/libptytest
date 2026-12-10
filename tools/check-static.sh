#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-12-10
# Tests manage.sh's static and static-full steps: the code quality check can fail.
#
# manage.sh's own functions are run on a throw-away repository: a new site past
# a check, a line added to the allow file by hand and a grown list must each
# fail (policies/code-design-model.md, "The measures are held by one static
# tool").  This tree must also have its allow file and configuration.
#
# Usage: check-static.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

mkdir -p "$ROOT/build/_selftest"
tmp="$(mktemp -d "$ROOT/build/_selftest/check-static-$$-XXXXXX")"
case "$tmp" in "$ROOT/build/_selftest/check-static-"*) ;; *) echo "ERROR: unsafe path: '$tmp'" >&2; exit 1 ;; esac
cleanup() {
    ( cd "$tmp" && rm -rf repo )
    rm -f "$tmp/out" "$tmp/green"
    rmdir "$tmp"
}
trap cleanup EXIT

fails=0
fail() { echo "check-static: FAIL: $1" >&2; cat "$tmp/out" >&2; fails=$((fails + 1)); }

for f in code-quality.allow code-quality.conf code-quality.arrows; do
    [ -f "$ROOT/$f" ] || { echo "check-static: FAIL: $f is missing" >&2; exit 1; }
done

export MANAGE_SOURCE_ONLY=1
# shellcheck disable=SC1091
source "$ROOT/manage.sh"
set -e

repo="$tmp/repo"
git init -q -b main "$repo"
git -C "$repo" config user.email t@example.org
git -C "$repo" config user.name t
mkdir "$repo/src"
printf 'int five(int a, int b, int c, int d, int e);\nint five(int a, int b, int c, int d, int e) { return a + b + c + d + e; }\n' \
    > "$repo/src/a.c"
SCRIPT_DIR="$repo"
QA_BASE=main
QUALITY_GREEN="$tmp/green"
unset CODE_QUALITY_SINCE

commit() { git -C "$repo" add -A && git -C "$repo" commit -q -m "$1"; }
passes() { "$1" > "$tmp/out" 2>&1 || fail "$2: $1 failed"; }
fails_with() {
    if "$1" > "$tmp/out" 2>&1; then
        fail "$3: $1 passed"
    elif ! grep -qF "$2" "$tmp/out"; then
        fail "$3: no '$2' in the output"
    fi
}

commit base
fails_with static_tree '[params] the function five' "a site that is not listed"
devboard-cli code-quality --init-allow "$repo" > "$tmp/out" 2>&1 || fail "no first allow file"
commit allow
git -C "$repo" checkout -q -b work
passes static_tree "the listed site"
record_quality_green
passes run_static_full "an unchanged list"

printf 'int six(int a, int b, int c, int d, int e, int f);\nint six(int a, int b, int c, int d, int e, int f) { return a + b + c + d + e + f; }\n' \
    > "$repo/src/b.c"
fails_with static_tree '[params] the function six' "a new site"
printf 'params\tsrc/b.c\tsix\t6\tby hand\n' >> "$repo/code-quality.allow"
fails_with static_tree 'a new line, the list can only shrink' "a hand-added line"
commit grown
fails_with run_static_full 'the listed sites grew from 1 to 2' "a grown list"

if [ "$fails" -ne 0 ]; then
    echo "check-static: $fails failure(s)" >&2
    exit 1
fi
echo "check-static: ok"
