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
# The series from project(): major.minor while the major is 0, else the major.
# Derived here on its own, not by the CMake function under test.
VERSION="$(sed -n 's/^project(libptytest VERSION \([0-9.]*\) .*/\1/p' "$ROOT/CMakeLists.txt")"
case "$VERSION" in
    0.*) SERIES="$(echo "$VERSION" | cut -d. -f1,2)" ;;
    [1-9]*) SERIES="${VERSION%%.*}" ;;
    *) echo "no project() version in CMakeLists.txt" >&2; exit 1 ;;
esac
RT_PKG="libptytest$SERIES"
DEV_PKG="libptytest$SERIES-dev"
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

# has <listing> <path regex> <what>
has() {
    grep -Eq "$2" <<<"$1" || fail "$3: no '$2' in the package"
}

# The names, the SONAME, the series in every -dev path and the minimum
# dependency of the two built packages (policies/packaging-and-release-model.md,
# "A shared library's SONAME follows the interface it promises").
check_series_packages() {
    local rt dev x="$ROOT/build/_pkgtest/x" sh soname version real files suffix
    rt="$(find "$COPY/build/packages" -name "${RT_PKG}_*.deb")"
    dev="$(find "$COPY/build/packages" -name "${DEV_PKG}_*.deb")"
    if [ -z "$rt" ] || [ -z "$dev" ]; then
        fail "$RT_PKG and $DEV_PKG were not both built"
        return
    fi
    [ "$(dpkg-deb -f "$rt" Package)" = "$RT_PKG" ] || fail "runtime package name"
    [ "$(dpkg-deb -f "$dev" Package)" = "$DEV_PKG" ] || fail "dev package name"
    version="$(dpkg-deb -f "$rt" Version)"
    sh="$(dpkg-deb -I "$rt" shlibs)"
    echo "shlibs: $sh"
    [ "$sh" = "libptytest $SERIES $RT_PKG (>= $version)" ] ||
        fail "shlibs does not ask for at least this version of $RT_PKG: $sh"
    mkdir -p "$x/rt" "$x/dev"
    dpkg-deb -x "$rt" "$x/rt"
    dpkg-deb -x "$dev" "$x/dev"
    real="$(find "$x/rt" -type f -name 'libptytest.so.*')"
    [ "$(basename "$real")" = "libptytest.so.$version" ] ||
        fail "real file '$(basename "$real")', expected libptytest.so.$version"
    soname="$(readelf -d "$real" | sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p')"
    [ "$soname" = "libptytest.so.$SERIES" ] || fail "SONAME '$soname'"

    files="$(cd "$x/dev" && find . ! -type d | sed 's|^\.||' | sort)"
    has "$files" "^/usr/include/ptytest$SERIES/ptytest\.h$" headers
    has "$files" "^/usr/include/ptytest$SERIES/pty_assert\.h$" headers
    has "$files" "^/usr/lib/[^/]+/ptytest$SERIES/libptytest\.so$" "linker name"
    has "$files" "^/usr/lib/[^/]+/ptytest$SERIES/libptytest\.a$" "static library"
    has "$files" "^/usr/lib/[^/]+/pkgconfig/ptytest-$SERIES\.pc$" pkg-config
    has "$files" "^/usr/lib/[^/]+/cmake/ptytest-$SERIES/ptytestConfigVersion\.cmake$" "CMake package"
    suffix="ptytest${SERIES//./}"
    has "$files" "^/usr/share/man/man3/pty_open\.3$suffix\.gz$" "man page"
    # Nothing of the dev package outside a path that names the series.
    local other
    other="$(grep -Ev "ptytest-?$SERIES(-dev)?(/|\.pc$|$)|$suffix\.gz$" <<<"$files" || [ $? -eq 1 ])"
    [ -z "$other" ] || fail "paths without the series: $other"
    # The linker name leads to the SONAME link of the runtime package.
    local link
    link="$(find "$x/dev" -type l -name libptytest.so)"
    [ "$(readlink "$link")" = "../libptytest.so.$SERIES" ] ||
        fail "linker name points to '$(readlink "$link")'"
}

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
            "$RT_PKG"_*.deb|"$DEV_PKG"_*.deb) ;;
            *) fail "unexpected entry '$f'" ;;
        esac
        # name_version_STAMP_commit_arch.deb: the stamp identifies the run.
        stamps+=("$(echo "$f" | awk -F_ '{print $3}')")
    done
    if [ "${#stamps[@]}" -eq 2 ] && [ "${stamps[0]}" != "${stamps[1]}" ]; then
        fail "packages of two runs: stamps ${stamps[0]} and ${stamps[1]}"
    fi
    check_series_packages
    if ! grep -q "allowed, same build: ${DEV_PKG}_.* Depends: $RT_PKG (= " "$LOGS/success.log"; then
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
    got="$(relation_verdict "$2" "libptytest0.1 libptytest0.1-dev")"
    [ "$got" = "$1" ] || fail "relation '$2': $got, expected $1"
}
table upward "libc6"
table upward "libc6 (>= 2.34)"
table upward "libc6 (>> 2.34)"
table forbidden "libc6 (= 2.41)"
table forbidden "libc6 (<< 3)"
table forbidden "libc6 (<= 2.41)"
table same-build "libptytest0.1 (= 0.1.0)"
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
