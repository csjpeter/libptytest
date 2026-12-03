#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-10-06
# Proves the build/packages/ output rule of manage.sh package in four scenarios.
# Proves the packaging output rule on a copy of the working tree:
#
#   1. a successful "package deb" leaves in build/packages/ exactly the
#      packages of that run -- planted stale files are gone, and every
#      package carries the same build stamp;
#   2. a package that fails lintian makes "package deb" exit non-zero and
#      leaves build/packages/ empty;
#   3. an exact dependency on a package of another repository is refused
#      the same way, while -dev's exact dependency on its own library is
#      allowed, and the library's shlibs asks for a minimum version;
#   4. a build that fails does the same.
#
# Only scenario 1 builds (a real "package deb" of a copy); 2 to 4 run
# do_package with the build and cpack replaced.  The copy lives in build/_pkgtest/ and is removed afterwards.
# See policies/packaging-and-release-model.md, "Where the output goes".
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[ -n "$ROOT" ] && [ -d "$ROOT/tools" ] || { echo "unsafe root '$ROOT'" >&2; exit 1; }
COPY="$ROOT/build/_pkgtest/src"
LOGS="$ROOT/build/_pkgtest/logs"
FAILS=0

remove_copy() {
    if [ -d "$ROOT/build/_pkgtest" ]; then
        ( cd "$ROOT/build" && rm -rf _pkgtest )
    fi
}

fail() {
    echo "FAIL: $*"
    FAILS=$((FAILS + 1))
}

# The packages directory's entries, one per line.
listing() {
    find "$COPY/build/packages" -mindepth 1 -printf '%f\n' | sort
}

# run_package <step>: runs "package deb" in the copy; output to a log file,
# printed when the outcome is not the expected one (see the callers).
run_package() {
    local rc=0
    ( cd "$COPY" && ./manage.sh package deb ) > "$LOGS/$1.log" 2>&1 || rc=$?
    echo "$rc"
}

show_log() {
    echo "----- $LOGS/$1.log (last 40 lines) -----"
    tail -n 40 "$LOGS/$1.log"
}

remove_copy
mkdir -p "$COPY" "$LOGS"
# The working tree as it is, committed or not, without build output.
( cd "$ROOT" && git ls-files -z --cached --others --exclude-standard ) |
    ( cd "$ROOT" && tar --null -T - -cf - ) | ( cd "$COPY" && tar -xf - )

# 1. success, over stale content
mkdir -p "$COPY/build/packages"
touch "$COPY/build/packages/stale_0.0.1_amd64.deb" "$COPY/build/packages/notes.txt"
mkdir -p "$COPY/build/packages/olddir"
rc=$(run_package success)
if [ "$rc" -ne 0 ]; then
    fail "package deb exited $rc on a clean tree"
    show_log success
else
    mapfile -t files < <(listing)
    echo "after success: ${files[*]}"
    if [ "${#files[@]}" -ne 2 ]; then
        fail "expected exactly 2 entries, found ${#files[@]}: ${files[*]}"
    fi
    stamps=()
    for f in "${files[@]}"; do
        case "$f" in
            libptytest0_*.deb|libptytest-dev_*.deb) ;;
            *) fail "unexpected entry '$f'" ;;
        esac
        # name_version_STAMP_commit_arch.deb: the stamp identifies the run.
        stamps+=("$(echo "$f" | awk -F_ '{print $3}')")
    done
    if [ "${#stamps[@]}" -eq 2 ] && [ "${stamps[0]}" != "${stamps[1]}" ]; then
        fail "packages of two runs: stamps ${stamps[0]} and ${stamps[1]}"
    fi
    # The library's shlibs, which every consumer inherits, asks for at
    # least this version (policies/packaging-and-release-model.md,
    # "Dependencies only ever look upward").
    rt="$(find "$COPY/build/packages" -name 'libptytest0_*.deb' | head -n 1)"
    if [ -n "$rt" ]; then
        sh="$(dpkg-deb -I "$rt" shlibs)"
        echo "shlibs: $sh"
        case "$sh" in
            *"libptytest0 (>= "*) ;;
            *) fail "shlibs does not ask for a minimum version: $sh" ;;
        esac
    fi
    if ! grep -q 'allowed, same build: libptytest-dev_.* Depends: libptytest0 (= ' "$LOGS/success.log"; then
        fail "the exact dependency of -dev on its own library was not recognised as allowed"
    fi
fi

# The rules read control text: a table covers them (relation_verdict).
export MANAGE_SOURCE_ONLY=1
# shellcheck disable=SC1091
source "$ROOT/manage.sh"
set -e
table() {  # table <expected> <relation>
    local got
    got="$(relation_verdict "$2" "libptytest0 libptytest-dev")"
    [ "$got" = "$1" ] || fail "relation '$2': $got, expected $1"
}
table upward "libc6"
table upward "libc6 (>= 2.34)"
table upward "libc6 (>> 2.34)"
table forbidden "libc6 (= 2.41)"
table forbidden "libc6 (<< 3)"
table forbidden "libc6 (<= 2.41)"
table same-build "libptytest0 (= 0.1.0)"
table forbidden "libptytest (= 0.1.0)"
echo "  relation table done"

# The failure scenarios: do_package with the build and cpack replaced, and
# the real lintian and dependency check on a small hand-made package.
FAKE="$ROOT/build/_pkgtest/fake"
PACKAGE_DIR="$COPY/build/packages"
SCRIPT_DIR="$COPY"
BUILD_DIR="$COPY/build"

# fake_deb <depends>: a minimal package at $FAKE/fake.deb.
fake_deb() {
    mkdir -p "$FAKE/tree/DEBIAN"
    printf 'Package: libfake\nVersion: 1\nArchitecture: all\nMaintainer: t <t@example.org>\nDepends: %s\nDescription: fake\n' \
        "$1" > "$FAKE/tree/DEBIAN/control"
    chmod 755 "$FAKE/tree" "$FAKE/tree/DEBIAN"
    dpkg-deb --root-owner-group --build "$FAKE/tree" "$FAKE/fake.deb"
}

# scenario <name> <expected message> <build status> <lintian: real|pass>
scenario() {
    local name="$1" want="$2" built="$3" lint="$4" rc=0
    mkdir -p "$PACKAGE_DIR"
    touch "$PACKAGE_DIR/stale.deb"
    ( build_release() { return "$built"; }
      cpack() { cp "$FAKE/fake.deb" "$PACKAGE_DIR/"; }
      if [ "$lint" = pass ]; then run_lintian() { :; }; fi
      do_package deb ) > "$LOGS/$name.log" 2>&1 || rc=$?
    if [ "$rc" -eq 0 ]; then
        fail "$name: do_package exited 0"
        show_log "$name"
    elif ! grep -q "$want" "$LOGS/$name.log"; then
        fail "$name: exit $rc, but no '$want'"
        show_log "$name"
    else
        echo "  scenario $name done"
    fi
    if [ -n "$(listing)" ]; then
        fail "$name: build/packages/ not empty: $(listing | tr '\n' ' ')"
    fi
}

# 2. lintian fails: the hand-made package has no changelog or copyright.
fake_deb "libc6"
scenario lintian 'package: lintian failed' 0 real
# 3. an exact dependency on another repository's package is refused
fake_deb "libc6 (= 2.41)"
scenario depends 'package: the dependency check failed' 0 pass
grep -q 'FORBIDDEN: fake.deb Depends: libc6 (= 2.41)' "$LOGS/depends.log" \
    || fail "depends: the forbidden relation is not named"
# 4. the build fails
scenario build 'package: the build failed' 1 real

if [ "$FAILS" -ne 0 ]; then
    echo "$FAILS check(s) failed; the copy is kept in $ROOT/build/_pkgtest for inspection"
    exit 1
fi
remove_copy
echo "package output rule: 4 scenarios and the relation table passed"
