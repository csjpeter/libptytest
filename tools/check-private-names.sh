#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-10-10
# Fails when a tracked file names the owner's private domain.
#
# policies/private-names-model.md: the domain is referenced nowhere.  This
# script must not contain the name itself, or it would fail its own check;
# the pattern is built from two parts joined here.
#
# Usage: check-private-names.sh [<project-dir>]
#        check-private-names.sh --self-test
#        check-private-names.sh --history [<project-dir>]   (commits that introduced it)
set -euo pipefail

PART_A="csaszar"
PART_B="[.]email"
PATTERN="${PART_A}${PART_B}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# check <dir>: prints the offending lines and sets HITS to their count.
# Returns 0 when no tracked file names the domain, 1 when some do, 2 when
# the search itself failed (its message stays on stderr): a failed search is
# never read as a clean tree, and the count is not squeezed into 8 bits.
HITS=0
check() {
    local dir="$1" out="" grc=0 hit
    HITS=0
    if ! git -C "$dir" rev-parse --is-inside-work-tree > /dev/null; then
        echo "not a git work tree: $dir"
        return 2
    fi
    out="$(git -C "$dir" grep -n -i -E "$PATTERN" -- .)" || grc=$?
    case "$grc" in
        0) ;;
        1) return 0 ;;   # git grep: no match
        *) echo "git grep failed in $dir (exit $grc)"; return 2 ;;
    esac
    while IFS= read -r hit; do
        echo "private domain: $hit"
        HITS=$((HITS + 1))
    done <<< "$out"
    return 1
}

self_test() {
    mkdir -p "$ROOT/build/_selftest"
    tmp="$(mktemp -d "$ROOT/build/_selftest/check-private-names-$$-XXXXXX")"
    case "$tmp" in "$ROOT/build/_selftest/check-private-names-"*) ;; *) echo "ERROR: unsafe path: '$tmp'" >&2; exit 1 ;; esac
    trap 'rm -f "$tmp/a.txt" "$tmp/index.good"; ( cd "$tmp" && rm -rf .git ); rmdir "$tmp"' EXIT
    git -C "$tmp" init -q
    printf 'contact: user@example.org\nCsaszar (Császár Péter)\n' > "$tmp/a.txt"
    git -C "$tmp" add -A
    local rc=0
    check "$tmp" > /dev/null || rc=$?
    [ "$rc" -eq 0 ] || { echo "self-test: a clean tree was rejected"; return 1; }

    printf 'mail: someone@%s.%s\n' "$PART_A" "email" > "$tmp/a.txt"
    git -C "$tmp" add -A
    rc=0; check "$tmp" > /dev/null || rc=$?
    [ "$rc" -ne 0 ] || { echo "self-test: an address under the domain passed"; return 1; }

    printf 'host: box.%s.%s\n' "$PART_A" "email" | tr 'a-z' 'A-Z' > "$tmp/a.txt"
    git -C "$tmp" add -A
    rc=0; check "$tmp" > /dev/null || rc=$?
    [ "$rc" -ne 0 ] || { echo "self-test: an upper-case host under the domain passed"; return 1; }

    # 256 hits: an exit status keeps 8 bits, so a count returned as the
    # status would read 0 here.
    for _ in $(seq 256); do printf 'a@%s.%s\n' "$PART_A" "email"; done > "$tmp/a.txt"
    git -C "$tmp" add -A
    rc=0; check "$tmp" > /dev/null || rc=$?
    [ "$rc" -eq 1 ] && [ "$HITS" -eq 256 ] ||
        { echo "self-test: 256 hits gave status $rc and count $HITS, not 1 and 256"; return 1; }

    # A search that fails (a broken index: git grep exits 128) is a failure,
    # not a clean tree.  Its own message is expected on stderr here.
    cp "$tmp/.git/index" "$tmp/index.good"
    printf 'broken' > "$tmp/.git/index"
    echo "self-test: the next git error (a broken index) is expected" >&2
    rc=0; check "$tmp" > /dev/null || rc=$?
    mv "$tmp/index.good" "$tmp/.git/index"
    [ "$rc" -eq 2 ] || { echo "self-test: a failed git grep gave status $rc, not 2"; return 1; }
    echo "check-private-names self-test: ok"
}

if [ "${1:-}" = "--self-test" ]; then
    self_test
    exit $?
fi


if [ "${1:-}" = "--history" ]; then
    dir="${2:-$ROOT}"
    # git log -S, all refs: the commits that added or removed the name.
    git -C "$dir" log --all --oneline -i -G "$PATTERN" -- . | cat
    exit 0
fi

rc=0
check "${1:-$ROOT}" || rc=$?
case "$rc" in
    0) echo "private-names: no tracked file names the private domain" ;;
    1) echo "private-names: $HITS line(s)" ;;
    *) echo "private-names: the search failed" ;;
esac
exit "$rc"
