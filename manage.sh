#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-10-03
# Maintenance front end of libptytest: build, test, coverage, package and check verbs.
#
# Every verb delegates to the real tool -- CMake, CTest, CPack, Valgrind,
# lcov -- and decides nothing their own configuration should decide.  The
# vocabulary is the workspace's: see policies/manage-sh-model.md.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Every build tree lives under build/, which "clean" removes as a whole and
# which is never committed.  build/ itself is the Release tree, so packages
# land in build/<package>_<version>_..._<arch>.deb as the packaging policy
# asks.
BUILD_DIR="$SCRIPT_DIR/build"
BUILD_DIR_DEBUG="$BUILD_DIR/_debug"
BUILD_DIR_TEST="$BUILD_DIR/_test"
# The coverage verb: the one instrumented build tree (.gcno), the raw
# counters per test kind that the devboard and the integrator read
# (policies/manage-sh-model.md), and the developer's report.
BUILD_DIR_COVBUILD="$BUILD_DIR/_coverage"
BUILD_DIR_COVERAGE="$BUILD_DIR/coverage"
BUILD_DIR_COVREPORT="$BUILD_DIR/_covreport"
BUILD_DIR_VALGRIND="$BUILD_DIR/_valgrind"
BUILD_DIR_CONSUMER="$BUILD_DIR/_consumer"
PACKAGE_DIR="$BUILD_DIR/packages"

# build/result/<verb>.result, written by test, functional, pty, valgrind and
# coverage (policies/manage-sh-model.md, "The integrator reads the output").
# The override exists so that tools/check-result.sh can test the runner
# without touching the real record.
RESULT_DIR="${MANAGE_RESULT_DIR:-$BUILD_DIR/result}"

# A suite that runs longer than this is a timeout (seconds).
# Above the hang limit of one test (TEST_HANG_S in tests/common).
SUITE_TIMEOUT="${MANAGE_SUITE_TIMEOUT:-600}"

# One line per run of a verb: "<UTC time> <verb> <seconds>s <ok|fail>".  The
# override exists so that tools/check-timing.sh can test the record without
# touching the real one (policies/manage-sh-model.md, "Every verb times itself").
TIMING_LOG="${MANAGE_TIMING_LOG:-$BUILD_DIR/timing.log}"

# QA 1 (check) skips the test suites when every path changed against the
# mainline matches one of these shell patterns (policies/testing-model.md,
# "QA levels").  Anything else, a test file included, runs all of QA 1.
NON_CODE_PATHS='*.md docs/* man/* LICENSE .gitignore'
# The suites QA 1 skips for such a diff.
QA1_SUITES="unit pty functional"
# The ref the changed paths are read against (the mainline).
QA_BASE="${MANAGE_QA_BASE:-origin/main}"

# The commit of the last green gate 2: the full code quality analysis compares
# the number of listed sites with it.  CODE_QUALITY_SINCE overrides it.
QUALITY_GREEN="$BUILD_DIR/code-quality.green"

JOBS="${JOBS:-$(nproc)}"

usage() {
    cat <<'USAGE'
Usage: ./manage.sh <command> [args]

Commands:
  deps                  Install build and test dependencies (apt or dnf; needs root);
                        includes test-base
  test-base             Create or refresh the test base containers in
                        /var/lib/lxc-bases (this project has none: says so, exit 0)
  build                 Release build (build/)
  debug                 Debug build with ASAN + UBSan (build/_debug)
  test [NAME...]        Unit tests, ASAN + UBSan -- the command run most often.
                        NAME: a suite, SUITE:TEST or a test, globs allowed;
                        -R REGEX selects suites; --list prints every name, read
                        from the test sources, builds nothing.  A
                        named run writes no result file
  pty [NAME...]         PTY tests: real programs through a real PTY, ASAN + UBSan
  coverage              Every suite once on one instrumented build; the raw
                        counters of each kind in build/coverage/KIND/, per-file
                        figures printed, no threshold (fails only with a suite)
  valgrind              Every unit suite under Valgrind on a clean Release build
  consumer              Build and run the example against the built .deb packages
  test-bins             Self-test tools/check-test-bins.sh, then build and check
                        that declared tests and build/tests/*/bin/ agree (every
                        build empties bin/ first, so a removed test leaves nothing)
  licence               Self-test tools/check-licence.sh, then check that every
                        file and declaration says GPL-3.0-only
  functional [NAME...]  Functional tests (tests/functional): the library through its
                        shared interface, a real child and a real PTY, ASAN + UBSan
  functional-coverage   Self-test tools/check-functional-coverage.sh, then fail if an
                        exported function or macro has no row in the map
                        docs/functional-coverage.md
  static                Every static check, each to its end, every failure listed
                        (licence, private-names, functional-coverage, test-bins,
                        test-sleeps, code-quality); non-zero on any.  The
                        devboard's merge gate runs it first; check runs none
  code-quality          Self-test tools/check-static.sh, then devboard-cli
                        code-quality: a new, grown or stale site against
                        code-quality.allow fails, and so does a line the
                        mainline's allow file does not have
  static-full           devboard-cli code-quality --deep: every site listed;
                        fails when code-quality.allow has more sites than at
                        the last green check-deep (CODE_QUALITY_SINCE overrides)
  private-names         Self-test tools/check-private-names.sh, then fail if a
                        tracked file names the owner's private domain
  scripts               The independent tooling self-tests of check, in a queue:
                        version, tag-build-test, timing-log, test-base-check,
                        qa-levels-test
  test-sleeps           Self-test tools/check-test-sleeps.sh, then fail on a sleep
                        in test code outside the wait helper
  check                 QA 1 (no static check): scripts, unit, pty, functional, package, consumer,
                        package-output; no valgrind and
                        no coverage.  When every path changed against the mainline
                        is non-code (NON_CODE_PATHS) the suites are skipped and
                        it says so.  Prints a summary to compare against CI
  check-deep            QA 2: unit, pty, functional (ASAN + UBSan), valgrind,
                        coverage, result-format and static-full; results in
                        build/result/
  qa-levels-test        Self-test tools/check-qa-levels.sh: which gates check
                        and check-deep run, and when check skips the suites
  package [deb|rpm|all] Build the packages into build/packages/ (emptied first;
                        left empty, exit non-zero, if the build, lintian or the
                        upward-only dependency check fails)
  test-base-check       Self-test tools/check-test-base.sh: test-base works alone,
                        is idempotent, is listed in help and run by deps
  version               Self-test tools/check-version.sh: the package version is
                        project_version.<commit count>, a tag takes no part
  tag-build VERSION     The annotated tag vVERSION on HEAD (message: the ticket
                        keys since the previous tag); never pushes (the host
                        pushes it with gh-push); the same tag at the same
                        commit again is fine.  package never tags or pushes
  tag-build-test        Self-test tools/check-tag-build.sh: tag-build tags and
                        pushes nothing, and package has no tag or push in it
  result-format         Self-test tools/check-result.sh (the suite runner and the
                        result file), then check build/result/*.result and the
                        coverage counters left by the verbs run before
  timing-log            Self-test tools/check-timing.sh: the timing record and
                        the gate line, including "not measured"
  timing [KEY-N]        Print "Gate 1 (PROJECT[, KEY-N]): <total>s (check, package,
                        install)" from build/timing.log; with a key, the line
                        names the ticket and is also commented on it (issue-cli)
  clean                 Remove build/
  help                  This message

Tests are declared in tests/CMakeLists.txt and built into
build/tests/<category>/bin/<name> (here: build/_test/tests/... for test/pty).
test, functional, pty, valgrind and coverage write build/result/<verb>.result.
One suite, or one test of a suite:
  ./manage.sh test test_screen
  ./manage.sh test test_screen:test_utf8
USAGE
}

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------

APT_DEPS="build-essential cmake pkg-config git valgrind lcov lintian dpkg-dev
          rpm file locales"
DNF_DEPS="gcc make cmake pkgconf-pkg-config git valgrind lcov rpm-build
          dpkg glibc-langpack-en"

# test-base: the project's test base containers in /var/lib/lxc-bases
# (policies/agent-container-model.md, section 4a).  libptytest tests run a
# real child on a real PTY on the host and need no container, so it has no
# base; the verb says so and succeeds.  deps includes it.
run_test_base() {
    echo "test-base: libptytest has no test base containers (nothing in /var/lib/lxc-bases to create or refresh)"
}

install_deps() {
    if command -v apt-get >/dev/null; then
        # shellcheck disable=SC2086
        apt-get update && apt-get install -y $APT_DEPS && run_test_base
    elif command -v dnf >/dev/null; then
        # shellcheck disable=SC2086
        dnf install -y $DNF_DEPS && run_test_base
    else
        echo "deps: no apt-get or dnf; install by hand:" >&2
        echo "  a C11 compiler, cmake >= 3.20, pkg-config, valgrind, lcov," >&2
        echo "  lintian, dpkg-deb, rpmbuild" >&2
        return 1
    fi
}

# ---------------------------------------------------------------------------
# Builds
#
# -DENABLE_COVERAGE is passed explicitly on every configure: coverage
# instrumentation is sticky in a CMake cache and would otherwise leak into
# release binaries and packages (policies/testing-model.md).
# ---------------------------------------------------------------------------

# licence: the checker must be able to fail (its self-test), then the tree.
run_licence() {
    "$SCRIPT_DIR/tools/check-licence.sh" --self-test
    "$SCRIPT_DIR/tools/check-licence.sh"
}

# private-names: the checker must be able to fail (its self-test), then the
# tree (policies/private-names-model.md).
run_private_names() {
    "$SCRIPT_DIR/tools/check-private-names.sh" --self-test
    "$SCRIPT_DIR/tools/check-private-names.sh"
}

# test-sleeps: the wait helper is the only place that sleeps; the checker
# must be able to fail (its self-test), then the tree.
run_test_sleeps() {
    "$SCRIPT_DIR/tools/check-test-sleeps.sh" --self-test
    "$SCRIPT_DIR/tools/check-test-sleeps.sh"
}

# static: the code quality check of the devboard (policies/code-design-model.md,
# "The measures are held by one static tool").  The tool decides; the settings
# are code-quality.conf, code-quality.arrows and code-quality.allow.
static_tree() {
    devboard-cli code-quality --base "$QA_BASE" "$SCRIPT_DIR"
}

# The self-test: this wiring must be able to fail; then the tree.
run_code_quality() {
    "$SCRIPT_DIR/tools/check-static.sh"
    static_tree
}

# static-full: the full analysis, failing when the listed sites grew.
run_static_full() {
    local since="${CODE_QUALITY_SINCE:-}"
    if [ -z "$since" ] && [ -s "$QUALITY_GREEN" ]; then
        since="$(cat "$QUALITY_GREEN")"
    fi
    devboard-cli code-quality --deep ${since:+--since "$since"} "$SCRIPT_DIR"
}

# record_quality_green: HEAD is what the next gate 2 compares with.
record_quality_green() {
    mkdir -p "$(dirname "$QUALITY_GREEN")"
    git -C "$SCRIPT_DIR" rev-parse HEAD > "$QUALITY_GREEN"
}

# test-bins: the checker must be able to fail (its self-test), then the
# Release tree is built and checked.  A stray file is planted in bin/ first,
# as a removed test leaves its executable: the build must not fail on it.
run_test_bins() {
    local stray="$BUILD_DIR/tests/unit/bin/removed_test"
    "$SCRIPT_DIR/tools/check-test-bins.sh" --self-test
    mkdir -p "$(dirname "$stray")" &&
    printf '#!/bin/sh\n' > "$stray" &&
    chmod 755 "$stray" &&
    build_release &&
    [ ! -e "$stray" ]
}

# check_test_bins <build-dir>: the declared tests and the files in
# <build-dir>/tests/<category>/bin/ are the same set.
check_test_bins() {
    "$SCRIPT_DIR/tools/check-test-bins.sh" "$1"
}

# build_tree <build-dir>: builds it with its tests/<category>/bin/ emptied
# first.  CMake keeps the executable of a removed target, and a reused tree
# would fail check_test_bins, and run the removed test; what is declared is
# linked again.
build_tree() {
    local dir="$1"
    [ -n "$dir" ] || { echo "ERROR: build_tree: no directory" >&2; return 1; }
    if [ -d "$dir/tests" ]; then
        find "$dir/tests" -mindepth 3 -maxdepth 3 -path "$dir/tests/*/bin/*" \
             ! -type d -delete || return 1
    fi
    cmake --build "$dir" --parallel "$JOBS"
}

# The Release build includes the tests: build/tests/<category>/bin/ is where
# the integrator finds and runs them (policies/testing-model.md).  They are
# not installed, so the packages do not change.
build_release() {
    cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_INSTALL_PREFIX=/usr \
          -DENABLE_COVERAGE=OFF -DPTYTEST_ENABLE_ASAN=OFF \
          -DPTYTEST_BUILD_TESTS=ON -DPTYTEST_TEST_WRAPPER= &&
    build_tree "$BUILD_DIR" &&
    check_test_bins "$BUILD_DIR" &&
    echo "Release build done: $BUILD_DIR"
}

build_debug_into() {
    local dir="$1"
    cmake -S "$SCRIPT_DIR" -B "$dir" -DCMAKE_BUILD_TYPE=Debug \
          -DENABLE_COVERAGE=OFF -DPTYTEST_ENABLE_ASAN=ON \
          -DPTYTEST_BUILD_TESTS=ON -DPTYTEST_TEST_WRAPPER= &&
    build_tree "$dir" &&
    check_test_bins "$dir"
}

build_debug() {
    build_debug_into "$BUILD_DIR_DEBUG"
    echo "Debug build done: $BUILD_DIR_DEBUG"
}

# ---------------------------------------------------------------------------
# The result file and the suite runner
#
# A verb that runs suites calls result_begin first.  From then on every exit
# path (success, failure, a failed build, a signal) writes the final
# build/result/<verb>.result from the state the runner collected
# (policies/manage-sh-model.md, "The result file").
# ---------------------------------------------------------------------------

R_VERB=""
R_START=0
R_STARTED=""
R_SUITES=()
R_SCOPES=()
R_ASSERT=0
R_FAILED=0
R_BAD=0

result_commit() {
    local c
    c="$(git -C "$SCRIPT_DIR" rev-parse --short HEAD)" || c=unknown
    if [ -n "$(git -C "$SCRIPT_DIR" status --porcelain)" ]; then
        c="$c+"
    fi
    echo "$c"
}

# result_write <status> <exit code>: the file, whole, through a rename.
result_write() {
    local file="$RESULT_DIR/$R_VERB.result" tmp
    tmp="$file.$$"
    {
        echo "format: manage-result/1"
        echo "verb: $R_VERB"
        echo "commit: $(result_commit)"
        echo "started: $R_STARTED"
        echo "seconds: $(( $(date +%s) - R_START ))"
        echo "exit: $2"
        echo "status: $1"
        echo "suites: ${#R_SUITES[@]}"
        echo "assertions: $R_ASSERT"
        echo "failed: $R_FAILED"
        local i
        for ((i = 0; i < ${#R_SCOPES[@]}; i++)); do echo "${R_SCOPES[$i]}"; done
        for ((i = 0; i < ${#R_SUITES[@]}; i++)); do echo "${R_SUITES[$i]}"; done
    } > "$tmp" && mv "$tmp" "$file"
}

# The EXIT trap: the final file, on every way out.
result_end() {
    local rc=$?
    trap - EXIT
    local status=pass
    if [ "$rc" -ne 0 ] || [ "$R_BAD" -ne 0 ]; then
        status=fail
        [ "${#R_SUITES[@]}" -gt 0 ] || status=error
    elif [ "${#R_SUITES[@]}" -eq 0 ]; then
        # Exit 0 with no suite run: the tests do not exist.
        status=error
        rc=1
    fi
    result_write "$status" "$rc" || echo "result: cannot write $RESULT_DIR/$R_VERB.result" >&2
    exit "$rc"
}

# result_begin <verb>: delete the old file, write "running", arm the trap.
result_begin() {
    R_VERB="$1"
    R_START="$(date +%s)"
    R_STARTED="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    R_SUITES=()
    R_SCOPES=()
    R_ASSERT=0
    R_FAILED=0
    R_BAD=0
    mkdir -p "$RESULT_DIR"
    rm -f "$RESULT_DIR/$R_VERB.result"
    trap result_end EXIT
    trap 'exit 143' TERM
    trap 'exit 130' INT
    result_write running 0
}

# run_suites <name prefix> <build dir> <categories> [wrapper, ; separated]
#
# Runs every executable in <build dir>/tests/<category>/bin/ with no
# arguments, under a timeout, each to its end: a failed suite does not stop
# the next, it makes the return status non-zero.  A suite's assertion counts
# are read from the runner's own summary line.  No skip: exit 77, a missing
# count and a missing suite directory are failures.
#
# The suites go through a work queue (PTY-44, policies/testing-model.md):
# one item is one suite, MANAGE_JOBS workers (default nproc) each take the
# next item, run it with its output in a file of its own and, when it ended,
# append that file whole to the console under one lock, so the output of two
# suites never mixes.  The result lines are written in the suite order, so
# the result file is the one of a serial run.  A suite that shares something
# with another would carry a resource mark (queue_needs) and run under a
# lock of that resource; none does now (docs/parallel-tests.md).
queue_needs() {  # queue_needs <suite name>: "-" or the resource the suite needs
    case "$1" in
        *) echo "-" ;;
    esac
}

# The suites and tests of a named run: SELECT[suite]="*" (all of it) or
# "test test ...".  Empty: every suite.
declare -A SELECT=()

# suite_verdict <exit code> <log>: prints "<status> <assertions> <failed>"
# and, for a verdict that is not a pass, the reason on stderr.
suite_verdict() {
    local code="$1" log="$2" counts a=0 f=0 status
    counts="$(awk '
        /^Assertions run: *[0-9]+/ { sub(/^Assertions run: */, ""); a = $1 + 0; have = 1 }
        /^Assertions failed: *[0-9]+/ { sub(/^Assertions failed: */, ""); f = $1 + 0 }
        /^[0-9]+ assertions, [0-9]+ failed/ { a = $1 + 0; f = $3 + 0; have = 1 }
        END { if (have) print a, f + 0 }' "$log")"
    if [ -n "$counts" ]; then
        a="${counts% *}"
        f="${counts#* }"
    fi
    if [ "$code" -eq 124 ]; then
        status=timeout
        a=0
        f=0
    elif [ "$code" -ge 128 ] || { [ "$code" -ne 0 ] && [ -z "$counts" ]; }; then
        status=crash
        a=0
        f=0
    elif [ "$code" -eq 0 ] && [ -n "$counts" ] && [ "$a" -ge 1 ] && [ "$f" -eq 0 ]; then
        status=pass
    else
        status=fail
        [ "$f" -ge 1 ] || f=1
        if [ "$code" -eq 77 ]; then
            echo "suite exit 77 (skip) is a failure here" >&2
        elif [ "$code" -eq 0 ]; then
            echo "suite exit 0 but no usable assertion count" >&2
        fi
    fi
    echo "$status $a $f"
}

# queue_worker <queue dir> <dir> <wrapper words...>: takes items (lines of
# "<index> <name> <bin> <needs>") from <queue dir>/order until none is left.
queue_worker() {
    local q="$1" dir="$2"
    shift 2
    local i name bin res out t0 code status a f
    while read -r i name bin res; do
        mkdir "$q/$i.claim" 2> /dev/null || continue
        out="$q/$i.out"
        t0="$(date +%s)"
        code=0
        local -a args=()
        # A named run of single tests: "-x NAME..." for this suite.
        if [ -n "${SELECT[${name##*/}]:-}" ] && [ "${SELECT[${name##*/}]}" != "*" ]; then
            read -r -a args <<< "-x ${SELECT[${name##*/}]}"
        fi
        if [ "$res" != "-" ]; then
            ( flock 8; cd "$dir/tests" && exec timeout "$SUITE_TIMEOUT" "$@" "$bin" ${args[@]+"${args[@]}"} ) \
                8> "$q/lock.$res" > "$out" 2>&1 || code=$?
        else
            ( cd "$dir/tests" && exec timeout "$SUITE_TIMEOUT" "$@" "$bin" ${args[@]+"${args[@]}"} ) \
                > "$out" 2>&1 || code=$?
        fi
        read -r status a f < <(suite_verdict "$code" "$out" 2>> "$out")
        {
            flock 9
            echo "=== suite $name"
            cat "$out"
            if [ "$status" != pass ]; then
                echo "suite $name: $status (exit $code)" >&2
            fi
        } 9>> "$q/console.lock"
        echo "$name $status $a $f $(( $(date +%s) - t0 ))" > "$q/$i.res"
    done < "$q/order"
}

run_suites() {
    local prefix="$1" dir="$2" cats="$3" rc=0
    local -a wrapper=()
    if [ -n "${4:-}" ]; then
        IFS=';' read -r -a wrapper <<< "$4"
    fi
    local cat bin name n=0 q jobs w i line st a f secs label
    local -a names=()
    mkdir -p "$RESULT_DIR/$R_VERB.logs"
    q="$(mktemp -d "$RESULT_DIR/$R_VERB.queue-XXXXXX")" || return 1
    case "$q" in "$RESULT_DIR/$R_VERB.queue-"*) ;; *) echo "ERROR: unsafe path: '$q'" >&2; return 1 ;; esac
    : > "$q/order"
    for cat in $cats; do
        for bin in "$dir/tests/$cat/bin/"*; do
            [ -f "$bin" ] && [ -x "$bin" ] || continue
            name="$(basename "$bin")"
            if [ -n "${SUITE_FILTER:-}" ] && ! [[ "$name" =~ $SUITE_FILTER ]]; then
                continue
            fi
            if [ "${#SELECT[@]}" -gt 0 ] && [ -z "${SELECT[$name]:-}" ]; then
                continue
            fi
            names+=("$prefix$name")
            printf '%03d %s %s %s\n' "$n" "$prefix$name" "$bin" "$(queue_needs "$name")" >> "$q/order"
            n=$((n + 1))
        done
    done
    if [ "$n" -gt 0 ]; then
        jobs="${MANAGE_JOBS:-$(nproc)}"
        [ "$jobs" -le "$n" ] || jobs="$n"
        : > "$q/console.lock"
        echo "--- $R_VERB: $n suites, $jobs workers ---"
        for w in $(seq "$jobs"); do
            queue_worker "$q" "$dir" ${wrapper[@]+"${wrapper[@]}"} &
        done
        wait
    fi
    # Verdicts in the suite order, as a serial run gives them.
    for i in "${!names[@]}"; do
        n="$(printf '%03d' "$i")"
        if [ ! -s "$q/$n.res" ]; then
            echo "suite ${names[$i]}: not run" >&2
            R_SUITES+=("suite: ${names[$i]} crash 0 0 0")
            R_BAD=$((R_BAD + 1))
            rc=1
            continue
        fi
        read -r label st a f secs < "$q/$n.res"
        R_SUITES+=("suite: $label $st $a $f $secs")
        R_ASSERT=$((R_ASSERT + a))
        R_FAILED=$((R_FAILED + f))
        cp -- "$q/$n.out" "$RESULT_DIR/$R_VERB.logs/${label//\//-}.log" || rc=1
        printf '  %-30s %4ss  %s\n' "$label" "$secs" "$st"
        if [ "$st" != pass ]; then
            R_BAD=$((R_BAD + 1))
            rc=1
        fi
    done
    # Only this run's own files, by literal name; the directory goes with rmdir.
    ( cd "$q" && rm -f -- ./*.out ./*.res ./order ./console.lock ./lock.* \
        && for c in ./*.claim; do [ ! -d "$c" ] || rmdir "$c"; done ) || return 1
    rmdir "$q" || return 1
    return "$rc"
}

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

# list_names <category> [<source root>]: every name a test verb takes, one per
# line: each suite and each SUITE:TEST.  Read from the sources, so it builds
# and runs nothing (policies/manage-sh-model.md, "--list builds nothing"):
# the suites are the project_test(<category> <name> SOURCES ...) lines of
# tests/CMakeLists.txt, the tests the TEST_CASE() entries of the suite's
# own table (static const TestCase tests[]) or its own "-l" answer, in the order the suite lists them.
list_names() {
    local cat="$1" root="${2:-$SCRIPT_DIR}" decl suite srcs src
    decl="$root/tests/CMakeLists.txt"
    [ -f "$decl" ] || { echo "list: $decl not found" >&2; return 1; }
    while read -r suite srcs; do
        echo "$suite"
        for src in $srcs; do
            [ -f "$root/tests/$src" ] || { echo "list: $root/tests/$src not found" >&2; return 1; }
            awk -v suite="$suite" '
                /static const TestCase tests\[\][[:space:]]*=/ { in_t = 1; next }
                in_t && /^[[:space:]]*};/ { in_t = 0 }
                # A suite that answers -l itself (tests/pty/test_tiny_menu.c).
                /strcmp\(argv\[1\], "-l"\)/ { in_l = 1; next }
                in_l && /return/ { in_l = 0 }
                in_l && match($0, /puts\("[A-Za-z0-9_]+"\)/) {
                    print suite ":" substr($0, RSTART + 6, RLENGTH - 8)
                }
                in_t && match($0, /TEST_CASE\([A-Za-z0-9_]+\)/) {
                    print suite ":" substr($0, RSTART + 10, RLENGTH - 11)
                }' "$root/tests/$src"
        done
    done < <(awk -v cat="$cat" '
        /^project_test\(/ {
            line = $0
            sub(/^project_test\([[:space:]]*/, "", line)
            sub(/\).*$/, "", line)
            n = split(line, w, /[[:space:]]+/)
            if (w[1] != cat) next
            out = w[2] " "
            on = 0
            for (i = 3; i <= n; i++) {
                if (w[i] == "SOURCES") { on = 1; continue }
                if (w[i] == "LIBS" || w[i] == "TIMEOUT") on = 0
                if (on) out = out w[i] " "
            }
            print out
        }' "$decl")
}

# select_names <names, one per line> <NAME...>: fills SELECT.  A NAME is a
# suite, SUITE:TEST or a test's own name, and may be a glob.  A NAME that
# matches nothing prints the names that exist and returns 2.
select_names() {
    local all="$1" want line suite t hit
    shift
    SELECT=()
    for want in "$@"; do
        hit=0
        while IFS= read -r line; do
            suite="${line%%:*}"
            t=""
            case "$line" in *:*) t="${line#*:}" ;; esac
            # shellcheck disable=SC2053
            if [[ "$line" == $want ]] || { [ -n "$t" ] && [[ "$t" == $want ]]; }; then
                hit=1
                if [ -z "$t" ]; then
                    SELECT[$suite]="*"
                elif [ "${SELECT[$suite]:-}" != "*" ]; then
                    case " ${SELECT[$suite]:-} " in
                        *" $t "*) ;;
                        *) SELECT[$suite]="${SELECT[$suite]:+${SELECT[$suite]} }$t" ;;
                    esac
                fi
            fi
        done <<< "$all"
        if [ "$hit" -eq 0 ]; then
            echo "no test named '$want'; the names are:" >&2
            echo "$all" >&2
            return 2
        fi
    done
}

# run_label <verb> <category> [--list | -R REGEX | NAME...]
#
# Only a run of the whole kind writes build/result/<verb>.result; a named run
# (and -R) leaves the last one alone and prints its own summary line.
run_label() {
    local verb="$1" label="$2" mode=whole
    shift 2
    SUITE_FILTER=""
    SELECT=()
    if [ $# -gt 0 ]; then
        case "$1" in
            --list) [ $# -eq 1 ] || { echo "$verb: --list takes nothing else" >&2; return 2; }
                mode=list ;;
            -R) [ $# -eq 2 ] || { echo "$verb: -R takes one regex" >&2; return 2; }
                SUITE_FILTER="$2"
                mode=named ;;
            -*|"") echo "$verb: unknown option '$1'" >&2; return 2 ;;
            *)  mode=named ;;
        esac
    fi
    if [ "$mode" = list ]; then
        # The list alone on stdout; nothing is configured, built or run.
        list_names "$label"
        return
    fi
    if [ "$mode" = whole ]; then
        result_begin "$verb"
    fi
    build_debug_into "$BUILD_DIR_TEST" || return 1
    if [ "$mode" = named ]; then
        R_VERB="named-$verb"
        R_SUITES=()
        R_ASSERT=0
        R_FAILED=0
        R_BAD=0
        if [ -z "$SUITE_FILTER" ]; then
            local all
            all="$(list_names "$label")" || return 1
            select_names "$all" "$@" || return
        fi
    fi
    # Evidence of an earlier run would be taken for this run's.
    if [ -d "$SCRIPT_DIR/build/_test/evidence" ]; then
        ( cd "$SCRIPT_DIR/build/_test" && rm -rf evidence )
    fi
    # halt_on_error: a sanitiser finding fails the suite instead of being
    # printed and forgotten.  A failed screen assertion leaves its evidence
    # (report, screen, screen with colours) under the build tree.  The
    # status is kept, not discarded, and returned after the hint.
    local rc=0
    export PTYTEST_EVIDENCE_DIR="$BUILD_DIR_TEST/evidence"
    export ASAN_OPTIONS="halt_on_error=1:detect_leaks=1"
    export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
    run_suites "" "$BUILD_DIR_TEST" "$label" || rc=$?
    if [ -d "$BUILD_DIR_TEST/evidence" ]; then
        echo "Evidence of failed assertions: $BUILD_DIR_TEST/evidence"
    fi
    if [ "$mode" = named ]; then
        named_summary || rc=1
    fi
    return "$rc"
}

# named_summary: the line of a named run; fails when no test ran.
named_summary() {
    local line label st rest f passed=0 failed=0 good bad
    for line in ${R_SUITES[@]+"${R_SUITES[@]}"}; do
        read -r _ label st rest <<< "$line"
        f="$RESULT_DIR/$R_VERB.logs/${label//\//-}.log"
        good="$(awk '/^  [A-Za-z0-9_]+ PASS \(/ { n++ } END { print n + 0 }' "$f")"
        bad="$(awk '/^  [A-Za-z0-9_]+ FAIL$/ { n++ } END { print n + 0 }' "$f")"
        # A suite that crashed or timed out names no failed test: count it.
        [ "$bad" -gt 0 ] || [ "$st" = pass ] || bad=1
        passed=$((passed + good))
        failed=$((failed + bad))
    done
    echo "named run: $passed passed, $failed failed"
    [ $((passed + failed)) -gt 0 ]
}

run_unit() { run_label test unit "$@"; }
run_pty()  { run_label pty pty "$@"; }
run_functional() { run_label functional functional "$@"; }

# functional-coverage: the checker must be able to fail (its self-test), then
# the map (policies/testing-model.md, "Every capability has a functional test").
run_functional_coverage() {
    "$SCRIPT_DIR/tools/check-functional-coverage.sh" --self-test
    "$SCRIPT_DIR/tools/check-functional-coverage.sh"
}

# result-format: the runner and the result file must be able to fail (the
# self-test), then the files the verbs left.
run_result_format() {
    "$SCRIPT_DIR/tools/check-result.sh" --self-test
    "$SCRIPT_DIR/tools/check-result.sh"
}

run_valgrind() {
    result_begin valgrind
    if ! command -v valgrind >/dev/null; then
        echo "valgrind is not installed; install it with: ./manage.sh deps" >&2
        return 1
    fi
    # A clean Release build: sanitiser and coverage instrumentation both
    # interfere with Valgrind's own.  Children of the tests (the fixture,
    # cat, sh) are not traced: the library is what is under examination.
    # Every unit suite, and only the unit suites (a kind with its own verb
    # is not run here).
    cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR_VALGRIND" -DCMAKE_BUILD_TYPE=Release \
          -DENABLE_COVERAGE=OFF -DPTYTEST_ENABLE_ASAN=OFF -DPTYTEST_BUILD_TESTS=ON \
          -DPTYTEST_TEST_WRAPPER= || return 1
    build_tree "$BUILD_DIR_VALGRIND" || return 1
    check_test_bins "$BUILD_DIR_VALGRIND" || return 1
    SUITE_FILTER=""
    run_suites "" "$BUILD_DIR_VALGRIND" unit \
        "valgrind;--error-exitcode=1;--leak-check=full;--errors-for-leak-kinds=definite;--track-fds=no;--quiet"
}

# build_coverage: the one instrumented tree; it holds every .gcno.
build_coverage() {
    if ! command -v lcov >/dev/null; then
        echo "lcov is not installed; install it with: ./manage.sh deps" >&2
        return 1
    fi
    cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR_COVBUILD" -DCMAKE_BUILD_TYPE=Debug \
          -DENABLE_COVERAGE=ON -DPTYTEST_ENABLE_ASAN=OFF -DPTYTEST_BUILD_TESTS=ON \
          -DPTYTEST_TEST_WRAPPER= || return 1
    build_tree "$BUILD_DIR_COVBUILD" || return 1
    check_test_bins "$BUILD_DIR_COVBUILD"
}

# remove_in <dir> <literal name...>: removes those entries of <dir>.  The
# guard matters: "cd ''" succeeds and changes nothing.
remove_in() {
    local dir="$1"
    shift
    [[ -n "$dir" && -d "$dir" ]] || { echo "ERROR: unsafe path: '$dir'" >&2; return 1; }
    local name
    for name in "$@"; do
        case "$name" in
            unit|functional|integration|pty|browser|external|html|tree) ;;
            *) echo "ERROR: unexpected name: '$name'" >&2; return 1 ;;
        esac
    done
    ( cd "$dir" && rm -rf -- "$@" )
}

# coverage_kind <kind>: the suites of one kind, once, their counters written
# under build/coverage/<kind>/ (GCOV_PREFIX), so no kind sees or zeroes the
# counters of another.  A counter that lands in the build tree anyway (a
# child that dropped the environment) is moved to <kind>/_stray/.
coverage_kind() {
    local kind="$1" rc=0 f to
    mkdir -p "$BUILD_DIR_COVERAGE/$kind"
    SUITE_FILTER=""
    GCOV_PREFIX="$BUILD_DIR_COVERAGE/$kind" \
        run_suites "$kind/" "$BUILD_DIR_COVBUILD" "$kind" || rc=1
    while IFS= read -r f; do
        to="$BUILD_DIR_COVERAGE/$kind/_stray/${f#"$BUILD_DIR_COVBUILD/"}"
        mkdir -p "$(dirname "$to")"
        mv -- "$f" "$to"
    done < <(find "$BUILD_DIR_COVBUILD" -name '*.gcda')
    return "$rc"
}

# line_counts <info>: "<covered> <total>" as lcov reports them.
line_counts() {
    local sum
    sum="$(lcov --summary "$1" | sed -n 's/.*lines\.*: *[0-9.]*% (\([0-9]*\) of \([0-9]*\) lines).*/\1 \2/p')"
    if [ -z "$sum" ]; then
        echo "coverage: could not read the line counts of $1" >&2
        return 1
    fi
    echo "$sum"
}

# coverage_capture <kind>: <kind>.info from that kind's counters, product code
# (src/) only, with the lines it never reached counted from base.info.  lcov
# wants the .gcda beside the .gcno, so a throwaway copy of the build tree
# receives the kind's counters; the copy goes again, so that the only .gcno
# files left are those of the build tree.
coverage_capture() {
    local kind="$1" work="$BUILD_DIR_COVREPORT" data="$BUILD_DIR_COVERAGE/$1"
    remove_in "$work" tree || return 1
    mkdir "$work/tree" || return 1
    cp -a "$BUILD_DIR_COVBUILD/." "$work/tree/" || return 1
    if [ -d "$data/_stray" ]; then
        cp -a "$data/_stray/." "$work/tree/" || return 1
    fi
    if [ -d "$data$BUILD_DIR_COVBUILD" ]; then
        cp -a "$data$BUILD_DIR_COVBUILD/." "$work/tree/" || return 1
    fi
    lcov --quiet --capture --directory "$work/tree" \
         --output-file "$work/$kind.raw.info" || return 1
    lcov --quiet --add-tracefile "$work/base.info" --add-tracefile "$work/$kind.raw.info" \
         --output-file "$work/$kind.all-files.info" || return 1
    lcov --quiet --extract "$work/$kind.all-files.info" "$SCRIPT_DIR/src/*" \
         --output-file "$work/$kind.info" || return 1
    remove_in "$work" tree
}

# coverage_report <kind...>: the per-file figures of each kind and of the
# union of all, for developers, and a scope line per kind in the result file.
coverage_report() {
    local work="$BUILD_DIR_COVREPORT" kind sum
    local -a union=()
    lcov --quiet --capture --initial --directory "$BUILD_DIR_COVBUILD" \
         --output-file "$work/base.info" || return 1
    for kind in "$@"; do
        coverage_capture "$kind" || return 1
        union+=(--add-tracefile "$work/$kind.info")
    done
    lcov --quiet "${union[@]}" --output-file "$work/union.info" || return 1
    for kind in "$@" union; do
        echo "=== $kind ==="
        lcov --list "$work/$kind.info" || return 1
        sum="$(line_counts "$work/$kind.info")" || return 1
        echo "Line coverage of src/, $kind: ${sum% *} of ${sum#* } lines"
        [ "$kind" = union ] ||
            R_SCOPES+=("scope: $kind build/coverage/$kind ${sum% *} ${sum#* }")
    done
    if command -v genhtml >/dev/null; then
        genhtml --quiet "$work/union.info" --output-directory "$work/html" || return 1
        echo "HTML report: $work/html/index.html"
    fi
}

# coverage: one instrumented build, every suite of every kind once, the raw
# counters per kind in build/coverage/<kind>/ for the devboard and the
# integrator (policies/manage-sh-model.md, "Coverage").  No threshold here:
# the verb fails only when a suite (or the build or the report) fails.
run_coverage() {
    result_begin coverage
    build_coverage || return 1
    # Counters of an earlier run would be counted as this run's.
    find "$BUILD_DIR_COVBUILD" -name '*.gcda' -delete
    mkdir -p "$BUILD_DIR_COVERAGE" "$BUILD_DIR_COVREPORT"
    remove_in "$BUILD_DIR_COVERAGE" unit functional integration pty browser external html || return 1
    remove_in "$BUILD_DIR_COVREPORT" tree html || return 1
    local kind rc=0
    local -a kinds=()
    for kind in unit functional integration pty browser; do
        [ -d "$BUILD_DIR_COVBUILD/tests/$kind/bin" ] || continue
        kinds+=("$kind")
        coverage_kind "$kind" || rc=1
    done
    if [ "${#kinds[@]}" -eq 0 ]; then
        echo "coverage: no test kind was built" >&2
        return 1
    fi
    coverage_report "${kinds[@]}" || return 1
    return "$rc"
}

# ---------------------------------------------------------------------------
# Packaging
#
# CPack builds the packages from the metadata in CMakeLists.txt.  Nothing
# about a package is decided here: no version, no dependency list, no file
# layout.  See policies/packaging-and-release-model.md.
# ---------------------------------------------------------------------------

# Removes everything in build/packages/ and recreates it empty.  Literal
# names only: the recursive delete never takes a variable.
empty_packages_dir() {
    mkdir -p "$SCRIPT_DIR/build" || return 1
    ( cd "$SCRIPT_DIR/build" && rm -rf packages && mkdir packages )
}

# package <deb|rpm|all>
#
# build/packages/ holds exactly the packages of this run: it is emptied
# first, CPack writes into it (CPACK_OUTPUT_FILE_PREFIX), and every .deb has
# to pass lintian.  On any failure the directory is left empty and the exit
# status is non-zero, so whoever collects it never takes a partial or stale
# set.  See policies/packaging-and-release-model.md, "Where the output goes".
#
# Every step is checked explicitly rather than through "set -e": a caller
# such as run_check invokes this as "do_package ... || rc=$?", and bash
# turns errexit off inside a function called that way.
do_package() {
    local kind="${1:-deb}" generators
    case "$kind" in
        deb) generators="DEB" ;;
        rpm) generators="RPM" ;;
        all) generators="DEB RPM" ;;
        *)
            echo "package: expected deb, rpm or all, got '$kind'" >&2
            return 1
            ;;
    esac

    if ! empty_packages_dir; then
        echo "package: cannot empty $PACKAGE_DIR" >&2
        return 1
    fi

    if ! build_release; then
        package_failed "the build"
        return 1
    fi

    local g
    for g in $generators; do
        # umask 022 here, not left to the caller: CPack copies the umask of
        # whoever runs it into the directory modes of the package.  See
        # policies/packaging-and-release-model.md, "The umask leak".
        if ! ( umask 022; cd "$BUILD_DIR" && cpack -G "$g" --config CPackConfig.cmake ); then
            package_failed "cpack -G $g"
            return 1
        fi
    done

    # A package that is not lintian-clean is not a result, nor is one that
    # forbids the upgrade of what it depends on.
    if [ "$kind" != rpm ] && ! run_lintian; then
        package_failed "lintian"
        return 1
    fi
    if [ "$kind" != rpm ] && ! check_depends_upward; then
        package_failed "the dependency check"
        return 1
    fi

    echo
    echo "Packages in $PACKAGE_DIR:"
    find "$PACKAGE_DIR" -mindepth 1 | sort
}

# tag-build VERSION
#
# The tag follows the package version and never decides it: vVERSION is the
# exact Debian version the build carries (build/version.txt), on the commit
# that was built.  The message lists the ticket keys named in the commits
# since the previous tag.  A tag that exists at HEAD is left as it is; one at
# another commit is an error, not moved.  It never pushes: the host pushes the
# tag with gh-push (policies/manage-sh-model.md).  MANAGE_TAG_REPO names
# another repository (tools/check-tag-build.sh).
do_tag_build() {
    local version="${1:-}" repo="${MANAGE_TAG_REPO:-$SCRIPT_DIR}" tag head prev range keys
    if [ -z "$version" ] || [ $# -gt 1 ]; then
        echo "usage: ./manage.sh tag-build VERSION" >&2
        return 2
    fi
    case "$version" in
        [0-9]*.[0-9]*) ;;
        *) echo "tag-build: '$version' is not a version" >&2; return 2 ;;
    esac
    tag="v$version"
    head="$(git -C "$repo" rev-parse HEAD)" || return 1
    if git -C "$repo" rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
        if [ "$(git -C "$repo" rev-parse "$tag^{commit}")" != "$head" ]; then
            echo "tag-build: $tag exists at another commit than HEAD $head" >&2
            return 1
        fi
        echo "tag-build: $tag already at HEAD"
        return 0
    fi
    prev="$(git -C "$repo" tag --list 'v*' --merged HEAD --sort=-v:refname | head -n 1)"
    range="HEAD"
    [ -z "$prev" ] || range="$prev..HEAD"
    keys="$(git -C "$repo" log --format=%B "$range" \
            | { grep -oE '[A-Z]+-[0-9]+' || [ $? -eq 1 ]; } | sort -u | tr '\n' ' ')"
    git -C "$repo" tag -a "$tag" -m "libptytest $version: ${keys:-no ticket keys}" || return 1
    echo "tag-build: $tag made at $head (not pushed)"
}

package_failed() {
    echo "package: $1 failed; $PACKAGE_DIR is left empty" >&2
    if ! empty_packages_dir; then
        echo "package: and $PACKAGE_DIR could not be emptied" >&2
    fi
}

# relation_verdict <relation> <packages of this build, space separated>: a
# pure function of the control text.  Prints "upward" (allows newer),
# "same-build" (pins a package of this build) or "forbidden".
relation_verdict() {
    case "$1" in
        *"(="*|*"(<<"*|*"(<="*) ;;
        *) echo upward; return ;;
    esac
    case " $2 " in
        *" ${1%% *} "*) echo same-build ;;
        *) echo forbidden ;;
    esac
}

# Every Depends, Pre-Depends, Recommends and Suggests of the built .debs
# allows newer versions: no "(=", "(<<" or "(<=" -- except on a package this
# same build produced (libptytestS-dev on libptytestS), which is upgraded
# together with it.  The shlibs file is held to the same rule, since every
# consumer inherits it.  See policies/packaging-and-release-model.md,
# "Dependencies only ever look upward".
check_depends_upward() {
    local deb own="" rc=0 field rel
    for deb in "$PACKAGE_DIR"/*.deb; do
        [ -f "$deb" ] || continue
        own="$own $(dpkg-deb -f "$deb" Package)"
    done
    for deb in "$PACKAGE_DIR"/*.deb; do
        [ -f "$deb" ] || continue
        for field in Depends Pre-Depends Recommends Suggests; do
            # One relation per line: "name (op version)", alternatives split.
            while IFS= read -r rel; do
                [ -n "$rel" ] || continue
                case "$(relation_verdict "$rel" "$own")" in
                    upward) ;;
                    same-build) echo "allowed, same build: $(basename "$deb") $field: $rel" ;;
                    *) echo "FORBIDDEN: $(basename "$deb") $field: $rel" >&2; rc=1 ;;
                esac
            done < <(dpkg-deb -f "$deb" "$field" | tr ',|' '\n\n' | sed 's/^ *//; s/ *$//')
        done
        local members shlibs
        members="$(dpkg-deb --ctrl-tarfile "$deb" | tar -tf -)" || return 1
        if grep -qx './shlibs' <<<"$members"; then
            shlibs="$(dpkg-deb -I "$deb" shlibs)" || return 1
            echo "shlibs of $(basename "$deb"): $shlibs"
            if [ "$(relation_verdict "$shlibs" "")" != upward ]; then
                echo "FORBIDDEN: shlibs of $(basename "$deb") pins its consumers: $shlibs" >&2
                rc=1
            fi
        fi
    done
    return "$rc"
}

run_lintian() {
    local deb rc=0 found=0
    for deb in "$PACKAGE_DIR"/*.deb; do
        [ -f "$deb" ] || continue
        found=1
        echo "--- $(basename "$deb")"
        # The control fields must parse before anything else is worth checking.
        dpkg-deb -f "$deb" Package Version Depends XB-Git-Commit XB-Build-Date || rc=1
        lintian --fail-on error,warning --info "$deb" || rc=1
    done
    if [ "$found" -eq 0 ]; then
        echo "lintian: no .deb in $PACKAGE_DIR" >&2
        return 1
    fi
    return "$rc"
}

# consumer -- the example, built and run against the content of the .deb
# packages: headers, pkg-config file, CMake package and shared library as a
# consuming project gets them.
run_consumer() {
    local root="$BUILD_DIR_CONSUMER/root" deb found=0
    # A fresh tree, so nothing from an earlier package can be picked up.
    if [ -d "$SCRIPT_DIR/build/_consumer" ]; then
        ( cd "$SCRIPT_DIR/build" && rm -rf _consumer )
    fi
    mkdir -p "$root"
    for deb in "$PACKAGE_DIR"/*.deb; do
        [ -f "$deb" ] || continue
        found=1
        dpkg-deb -x "$deb" "$root"
    done
    if [ "$found" -eq 0 ]; then
        echo "consumer: no .deb in $PACKAGE_DIR; run ./manage.sh package first" >&2
        return 1
    fi

    local libdir
    libdir="$(dirname "$(find "$root" -name 'libptytest.so.*' -type f | head -n 1)")"
    local pc_dir="$libdir/pkgconfig"
    # The module carries the series (ptytest-0.1): take the one the package has.
    local pc module
    pc="$(find "$pc_dir" -name 'ptytest-*.pc')"
    module="$(basename "$pc" .pc)"

    echo "=== pkg-config ==="
    local cflags libs
    cflags="$(PKG_CONFIG_SYSROOT_DIR="$root" PKG_CONFIG_LIBDIR="$pc_dir" \
              pkg-config --cflags "$module")"
    libs="$(PKG_CONFIG_SYSROOT_DIR="$root" PKG_CONFIG_LIBDIR="$pc_dir" \
            pkg-config --libs "$module")"
    echo "cflags: $cflags"
    echo "libs:   $libs"
    # shellcheck disable=SC2086
    cc -std=c11 -Wall -Wextra -Werror $cflags -o "$BUILD_DIR_CONSUMER/test-pc" \
       "$SCRIPT_DIR/tests/pty/test_tiny_menu.c" $libs
    cc -std=c11 -Wall -Wextra -Werror -o "$BUILD_DIR_CONSUMER/tiny-menu" \
       "$SCRIPT_DIR/examples/tiny_menu.c"
    LD_LIBRARY_PATH="$libdir" timeout 300 \
        "$BUILD_DIR_CONSUMER/test-pc" "$BUILD_DIR_CONSUMER/tiny-menu"

    echo "=== CMake find_package ==="
    cmake -S "$SCRIPT_DIR/examples/consumer" -B "$BUILD_DIR_CONSUMER/cmake" \
          -DCMAKE_PREFIX_PATH="$root/usr"
    cmake --build "$BUILD_DIR_CONSUMER/cmake" --parallel "$JOBS"
    LD_LIBRARY_PATH="$libdir" timeout 300 \
        "$BUILD_DIR_CONSUMER/cmake/test-tiny-menu" "$BUILD_DIR_CONSUMER/cmake/tiny-menu"
}

# ---------------------------------------------------------------------------
# check -- every gate, each with its log, and a summary.
# ---------------------------------------------------------------------------

# changed_paths: the paths changed against the mainline (committed, staged,
# unstaged and untracked), one per line.  Fails, printing nothing, when the
# base is unknown: the caller then runs everything.
changed_paths() {
    local base
    base="$(git -C "$SCRIPT_DIR" merge-base HEAD "$QA_BASE")" || return 1
    git -C "$SCRIPT_DIR" diff --name-only "$base" || return 1
    git -C "$SCRIPT_DIR" ls-files --others --exclude-standard
}

# all_non_code: reads paths on stdin; succeeds only if there is at least one
# and every one matches NON_CODE_PATHS.
all_non_code() {
    local path pat n=0 hit
    # The patterns must stay patterns: no expansion against the cwd.
    set -f
    while IFS= read -r path; do
        [ -n "$path" ] || continue
        n=$((n + 1))
        hit=0
        for pat in $NON_CODE_PATHS; do
            # shellcheck disable=SC2254
            case "$path" in $pat) hit=1; break ;; esac
        done
        [ "$hit" -eq 1 ] || { set +f; return 1; }
    done
    set +f
    [ "$n" -gt 0 ]
}

# The gates, in order.  "scripts" is one queued step of independent checks
# (SCRIPT_ITEMS); it always runs.
CHEAP_GATES="scripts"
SCRIPT_ITEMS="version tag-build-test timing-log test-base-check qa-levels-test"
# The static checks (policies/manage-sh-model.md): they read the sources and
# start no program under test.  check runs none of them; the devboard's merge
# gate runs "static" first, by itself.
STATIC_ITEMS="licence private-names functional-coverage test-bins test-sleeps code-quality"
PACKAGE_GATES="package consumer package-output"

# qa1_gates: reads the changed paths on stdin and prints the gates of QA 1,
# one line; for a non-code diff it prints the skip notice on stderr and the
# suites are left out.  No valgrind, no coverage, ever.
qa1_gates() {
    if all_non_code; then
        echo "no code changed: suites skipped: $QA1_SUITES" >&2
        echo "$CHEAP_GATES $PACKAGE_GATES"
    else
        echo "$CHEAP_GATES $QA1_SUITES $PACKAGE_GATES"
    fi
}

# qa2_gates: the gates of check-deep.
qa2_gates() {
    echo "unit pty functional valgrind coverage result-format static-full"
}

# run_queue <label> <dir-name> <items...>: the items through a queue of MANAGE_JOBS
# workers, each a manage.sh of its own with its output in its own file,
# appended whole under one lock when it ends.  Every item runs; each gets a
# "NAME PASS" or "NAME FAIL" line.
run_queue() {
    local label="$1" dir="$BUILD_DIR/$2" item rc=0 passed=0 failed=0 items="${*:3}"
    mkdir -p "$dir"
    : > "$dir/console.lock"
    for item in $items; do rm -f "$dir/$item.out" "$dir/$item.rc"; done
    # shellcheck disable=SC2086,SC2016
    printf '%s\n' $items | xargs -P "${MANAGE_JOBS:-$(nproc)}" -I{} bash -c '
        dir="$1" manage="$2" item="$3" code=0
        "$manage" "$item" > "$dir/$item.out" 2>&1 || code=$?
        echo "$code" > "$dir/$item.rc"
        {
            flock 9
            echo "=== item $item"
            cat "$dir/$item.out"
            if [ "$code" -eq 0 ]; then echo "  $item PASS"; else echo "  $item FAIL"; fi
        } 9>> "$dir/console.lock"
    ' _ "$dir" "$SCRIPT_DIR/manage.sh" {} || rc=1
    for item in $items; do
        if [ -s "$dir/$item.rc" ] && [ "$(cat "$dir/$item.rc")" = 0 ]; then
            passed=$((passed + 1))
        else
            failed=$((failed + 1))
            rc=1
        fi
    done
    echo "$label: $passed passed, $failed failed"
    return "$rc"
}

run_scripts() { run_queue scripts _scripts $SCRIPT_ITEMS; }

# static: every static check, each to its end, every failure listed; non-zero on any.
run_static() { run_queue static _static $STATIC_ITEMS; }

# failed_tests <step> <log>: one line per failed test of a failed step:
# step, suite, test, cause, log:line.
failed_tests() {
    awk -v step="$1" -v log_file="$2" '
        function out(suite, test, why, line) {
            printf "  %s | %s | %s | %s | %s:%d\n", step, suite, test, why, log_file, line
            n++
        }
        function reset() { test = ""; cause = ""; at = 0 }
        /^=== (suite|item) / { suite = $3; reset(); named = 0; last = ""; next }
        /^  [A-Za-z0-9_]+\.\.\.$/ { reset(); test = $1; sub(/\.\.\.$/, "", test); next }
        /^  \[(FAIL|FATAL)\] / || /(^|[ :])FAIL: / || /runtime error:|ERROR: [A-Za-z]*Sanitizer/ {
            if (cause == "") { cause = $0; sub(/^ +/, "", cause); at = NR }
        }
        /^  [A-Za-z0-9_]+ FAIL$/ && $1 == test {
            out(suite, test, cause == "" ? "see the log" : cause, at ? at : NR)
            named = 1; reset(); next
        }
        /^  [a-z-]+ FAIL$/ && $1 == suite {
            out("-", suite, cause == "" ? last : cause, at ? at : NR); reset(); next
        }
        /^suite [^ ]+: (fail|crash|timeout) / {
            if (!named) out(suite, test == "" ? "-" : test, cause == "" ? $0 : cause, at ? at : NR)
            reset(); next
        }
        NF { last = $0; lastnr = NR }
        END { if (!n) out("-", "-", cause != "" ? cause : last, at ? at : lastnr) }
    ' "$2"
}

# run_gates <gates>: each gate with its log, and a summary.
run_gates() {
    mkdir -p "$BUILD_DIR"
    local logdir="$BUILD_DIR/_logs"
    mkdir -p "$logdir"

    local gates="$1"
    local -A result
    local g rc failed=0 n=0 m
    local -a bad=()
    m="$(wc -w <<< "$gates")"
    for g in $gates; do
        # policies/manage-sh-model.md: one "step N/M: NAME" line per step, M
        # being the steps this run does (skipped ones are not in $gates).
        n=$((n + 1))
        echo "step $n/$m: $g"
        rc=0
        # Each gate is a manage.sh process of its own.  Called as a function
        # under "|| rc=$?", a gate would run with errexit switched off (bash
        # ignores "set -e" inside anything whose status is tested), and a
        # failing step in its middle would be forgotten if a later one
        # succeeded.  A separate process keeps "set -e" in force.  The
        # output goes to the console and the step's log alike (pipefail).
        case "$g" in
            package)        "$SCRIPT_DIR/manage.sh" package all ;;
            package-output) timeout 900 "$SCRIPT_DIR/tools/check-package-output.sh" ;;
            unit)           "$SCRIPT_DIR/manage.sh" test ;;
            *)              "$SCRIPT_DIR/manage.sh" "$g" ;;
        esac 2>&1 | tee "$logdir/$g.log" || rc=$?
        if [ "$rc" -eq 0 ]; then
            result[$g]=PASS
            echo "$g PASS"
        else
            result[$g]="FAIL (exit $rc, see $logdir/$g.log)"
            echo "$g FAIL (exit $rc)"
            bad+=("$g")
            failed=$((failed + 1))
        fi
    done

    echo
    echo "=== summary ==="
    if [ "$failed" -ne 0 ]; then
        echo "failed tests (step | suite | test | cause | log:line):"
        for g in "${bad[@]}"; do failed_tests "$g" "$logdir/$g.log"; done
    fi
    for g in $gates; do printf '%-15s %s\n' "$g" "${result[$g]}"; done
    local logs=() l
    for l in unit pty functional coverage; do
        case " $gates " in *" $l "*) logs+=("$logdir/$l.log") ;; esac
    done
    if [ "${#logs[@]}" -gt 0 ]; then
        awk '/^(Assertions run|Line coverage)/ { print; n++ }
             END { if (!n) print "  (no assertion counts or coverage figure found in the logs)" }' "${logs[@]}"
    fi
    if [ "$failed" -ne 0 ]; then
        echo "$failed gate(s) failed."
        return 1
    fi
    echo "All gates passed."
}

# check: QA 1.  A base that cannot be read means everything runs.
run_check() {
    local paths gates
    if paths="$(changed_paths)"; then
        gates="$(printf '%s\n' "$paths" | qa1_gates)"
    else
        echo "check: cannot read the changes against $QA_BASE: running all of QA 1" >&2
        gates="$(printf '' | qa1_gates)"
    fi
    run_gates "$gates"
}

# check-deep: QA 2.
run_check_deep() {
    run_gates "$(qa2_gates)" || return 1
    record_quality_green
}

clean() {
    # Enter the directory, then delete a literal name: a recursive delete
    # never takes a bare variable.  The guard matters: "cd ''" succeeds and
    # changes nothing.
    [ -n "$SCRIPT_DIR" ] && [ -d "$SCRIPT_DIR" ] || {
        echo "clean: SCRIPT_DIR is not a directory: '$SCRIPT_DIR'" >&2
        return 1
    }
    ( cd "$SCRIPT_DIR" && rm -rf build )
    echo "Cleaned."
}

# ---------------------------------------------------------------------------
# Timing: every verb that does work appends its wall-clock seconds to the
# record; "timing" prints the gate line from it.  Nothing is estimated.
# ---------------------------------------------------------------------------

# gate_record: prints the log lines a gate line is made from: the latest
# successful run of each of check, package and install (install-deb).  This
# is the measured record; two reports are the same when their records are.
gate_record() {
    [ -s "$TIMING_LOG" ] || return 0
    awk '
        $4 == "ok" && ($2 == "check" || $2 == "package" || $2 == "install" || $2 == "install-deb") {
            v = ($2 == "install-deb") ? "install" : $2
            last[v] = $0
        }
        END {
            split("check package install", order, " ")
            for (i = 1; i <= 3; i++) if (order[i] in last) print last[order[i]]
        }' "$TIMING_LOG"
}

# gate_line [KEY-N]: prints "Gate 1 (PROJECT, KEY-N): <total>s (check <s>s,
# package <s>s, install <s>s)" from the record; PROJECT is the directory name
# of the project, ", KEY-N" is left out with no key; a part with no record is
# left out.  With nothing recorded: "Gate 1 (PROJECT, KEY-N): not measured",
# exit status 1.
gate_line() {
    local line="" who
    who="$(basename "$SCRIPT_DIR")${1:+, $1}"
    line="$(gate_record | awk -v who="$who" '
        {
            v = ($2 == "install-deb") ? "install" : $2
            secs[v] = $3; sub("s$", "", secs[v])
        }
        END {
            n = 0; total = 0; parts = ""
            split("check package install", order, " ")
            for (i = 1; i <= 3; i++) {
                v = order[i]
                if (v in secs) {
                    parts = parts (n ? ", " : "") v " " secs[v] "s"
                    total += secs[v]; n++
                }
            }
            if (n) printf "Gate 1 (%s): %ds (%s)\n", who, total, parts
        }')"
    if [ -z "$line" ]; then
        echo "Gate 1 ($who): not measured"
        return 1
    fi
    echo "$line"
}

# run_timing [KEY-N]: prints the gate line; with a key posts it as a comment
# unless the measured record is the one last posted for that key (kept in
# timing.posted next to the log).  A re-run verb or newer code gives a new
# record, so its line is posted even when the text is identical.
run_timing() {
    local line rc=0 record sum posted tmp
    line="$(gate_line "${1:-}")" || rc=$?
    echo "$line"
    if [ -n "${1:-}" ]; then
        record="$(gate_record)"
        sum="$(printf '%s\n' "$record" | cksum | awk '{print $1 "-" $2}')"
        posted="$(dirname "$TIMING_LOG")/timing.posted"
        if [ -n "$record" ] && [ -f "$posted" ] \
           && grep -qxF "$1 $sum" "$posted"; then
            echo "timing: record already posted for $1; nothing posted"
            return "$rc"
        fi
        # A key with nothing measured still gets the honest line.
        "${ISSUE_CLI:-issue-cli}" issue comment "$1" "$line" || return 1
        if [ -n "$record" ]; then
            mkdir -p "$(dirname "$posted")"
            tmp="$posted.$$"
            { [ ! -f "$posted" ] || grep -v "^$1 " "$posted" || [ $? -eq 1 ]; 
              printf '%s %s\n' "$1" "$sum"; } > "$tmp"
            mv "$tmp" "$posted"
        fi
    fi
    return "$rc"
}

# tools/check-result.sh sources this file to test the runner.
[ -z "${MANAGE_SOURCE_ONLY:-}" ] || return 0

cmd="${1:-help}"
[ $# -gt 0 ] && shift

# Verbs that do work time themselves: the verb runs as a child manage.sh so
# that its own "set -e" stays in force, and its start, end and status are
# read here.  MANAGE_INNER marks that child for one level only; the verbs it
# starts (check runs its gates this way) are timed in turn.
case "$cmd" in
    deps|test-base|build|debug|test|pty|functional|functional-coverage|coverage|valgrind|consumer|\
    scripts|test-sleeps|licence|private-names|test-bins|version|tag-build-test|timing-log|test-base-check|qa-levels-test|code-quality|static|static-full|result-format|check|check-deep|package)
        if [ -z "${MANAGE_INNER:-}" ]; then
            t_start="$(date +%s)"
            t_rc=0
            MANAGE_INNER=1 "$SCRIPT_DIR/manage.sh" "$cmd" "$@" || t_rc=$?
            t_end="$(date +%s)"
            t_state=ok
            [ "$t_rc" -eq 0 ] || t_state=fail
            mkdir -p "$(dirname "$TIMING_LOG")"
            t_commit="$(git -C "$SCRIPT_DIR" rev-parse --short HEAD || echo unknown)"
            if [ -n "$(git -C "$SCRIPT_DIR" status --porcelain)" ]; then
                t_commit="$t_commit+"
            fi
            printf '%s %s %ss %s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$cmd" \
                   "$((t_end - t_start))" "$t_state" "$t_commit" >> "$TIMING_LOG"
            exit "$t_rc"
        fi
        unset MANAGE_INNER
        ;;
esac

case "$cmd" in
    deps)      install_deps ;;
    test-base) run_test_base ;;
    test-base-check) "$SCRIPT_DIR/tools/check-test-base.sh" ;;
    build)     build_release ;;
    debug)     build_debug ;;
    test)      run_unit "$@" ;;
    pty)       run_pty "$@" ;;
    functional) run_functional "$@" ;;
    functional-coverage) run_functional_coverage ;;
    coverage)  run_coverage ;;
    valgrind)  run_valgrind ;;
    consumer)  run_consumer ;;
    scripts)   run_scripts ;;
    test-sleeps) run_test_sleeps ;;
    licence) run_licence ;;
    private-names) run_private_names ;;
    test-bins) run_test_bins ;;
    code-quality) run_code_quality ;;
    static)    run_static ;;
    static-full) run_static_full ;;
    check)     run_check ;;
    check-deep) run_check_deep ;;
    qa-levels-test) "$SCRIPT_DIR/tools/check-qa-levels.sh" ;;
    timing)    run_timing "$@" ;;
    version)   "$SCRIPT_DIR/tools/check-version.sh" ;;
    tag-build) do_tag_build "$@" ;;
    tag-build-test) "$SCRIPT_DIR/tools/check-tag-build.sh" ;;
    timing-log) "$SCRIPT_DIR/tools/check-timing.sh" ;;
    result-format) run_result_format ;;
    package)   do_package "${1:-deb}" ;;
    clean)     clean ;;
    help|-h|--help) usage ;;
    *)
        echo "unknown command: $cmd" >&2
        usage >&2
        exit 2
        ;;
esac
