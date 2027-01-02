#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-10-27
# Tests manage.sh's suite runner and the format of build/result/<verb>.result.
#
# policies/manage-sh-model.md, "The integrator reads the output": test,
# functional, pty, valgrind and coverage write one result file in the format
# manage-result/1.  Without arguments this script checks the files the verbs
# left (they must exist, parse and agree with their exit code) and the
# counters coverage left per test kind in build/coverage/KIND/, with every
# declared test run once.  With --self-test it first proves that the runner,
# the validator and the coverage verb (on a small fake project) can fail.
#
# Usage: check-result.sh [--self-test]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
fails=0

fail() { echo "check-result: FAIL: $1" >&2; fails=$((fails + 1)); }

# validate <file> <verb>: the integrator's own checks, in shell.  Prints the
# first problem and returns non-zero.
validate() {
    local file="$1" verb="$2" line key value n=0 nsuite=0 sa=0 sf=0 bad=0 scopes=0
    local -A kv=()
    local -a order=(format verb commit started seconds exit status suites assertions failed)
    local -a suites=()
    problem() { echo "$file: $1" >&2; return 1; }
    [ -f "$file" ] || { problem "missing"; return 1; }
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
            *": "*) ;;
            *) problem "line $((n + 1)) is not 'key: value': '$line'"; return 1 ;;
        esac
        key="${line%%: *}"
        value="${line#*: }"
        if [ "$n" -lt 10 ]; then
            [ "$key" = "${order[$n]}" ] || { problem "line $((n + 1)): expected '${order[$n]}', got '$key'"; return 1; }
            kv[$key]="$value"
        elif [ "$key" = suite ]; then
            suites+=("$value")
        elif [ "$key" = scope ]; then
            scopes=$((scopes + 1))
        fi
        n=$((n + 1))
    done < "$file"
    [ "$n" -ge 10 ] || { problem "fewer than the 10 header lines"; return 1; }
    [ "${kv[format]}" = "manage-result/1" ] || { problem "format is '${kv[format]}'"; return 1; }
    [ "${kv[verb]}" = "$verb" ] || { problem "verb is '${kv[verb]}', expected '$verb'"; return 1; }
    [[ "${kv[commit]}" =~ ^[0-9a-f]+\+?$ ]] || { problem "commit '${kv[commit]}'"; return 1; }
    [[ "${kv[started]}" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9:]{8}Z$ ]] || { problem "started '${kv[started]}'"; return 1; }
    for key in seconds exit suites assertions failed; do
        [[ "${kv[$key]}" =~ ^[0-9]+$ ]] || { problem "$key '${kv[$key]}' is not a number"; return 1; }
    done
    case "${kv[status]}" in
        pass|fail|error) ;;
        running) problem "status is still running"; return 1 ;;
        *) problem "status '${kv[status]}'"; return 1 ;;
    esac
    if [ "${kv[exit]}" -eq 0 ] && [ "${kv[status]}" != pass ]; then
        problem "exit 0 with status ${kv[status]}"; return 1
    fi
    if [ "${kv[exit]}" -ne 0 ] && [ "${kv[status]}" = pass ]; then
        problem "exit ${kv[exit]} with status pass"; return 1
    fi
    [ "${#suites[@]}" -eq "${kv[suites]}" ] || { problem "suites is ${kv[suites]}, ${#suites[@]} suite lines"; return 1; }
    local -A seen=()
    local s name st a f t
    for s in ${suites[@]+"${suites[@]}"}; do
        read -r name st a f t extra <<< "$s"
        [ -z "${extra:-}" ] && [ -n "${t:-}" ] || { problem "bad suite line '$s'"; return 1; }
        [[ "$a$f$t" =~ ^[0-9]+$ ]] || { problem "bad numbers in '$s'"; return 1; }
        [ -z "${seen[$name]:-}" ] || { problem "suite $name twice"; return 1; }
        seen[$name]=1
        case "$st" in
            pass) [ "$a" -ge 1 ] || { problem "pass suite $name with no assertions"; return 1; } ;;
            fail|crash|timeout) bad=$((bad + 1)) ;;
            *) problem "suite status '$st'"; return 1 ;;
        esac
        sa=$((sa + a)); sf=$((sf + f)); nsuite=$((nsuite + 1))
    done
    [ "$sa" -eq "${kv[assertions]}" ] || { problem "assertions ${kv[assertions]}, suites sum $sa"; return 1; }
    [ "$sf" -eq "${kv[failed]}" ] || { problem "failed ${kv[failed]}, suites sum $sf"; return 1; }
    if [ "${kv[status]}" = pass ]; then
        [ "$bad" -eq 0 ] && [ "${kv[failed]}" -eq 0 ] || { problem "pass with a failed suite"; return 1; }
        [ "$nsuite" -ge 1 ] && [ "${kv[assertions]}" -ge 1 ] || { problem "pass with no tests"; return 1; }
    fi
    if [ "$verb" = coverage ] && [ "${kv[status]}" = pass ] && [ "$scopes" -lt 1 ]; then
        problem "coverage pass without a scope line"; return 1
    fi
    return 0
}

# --- the files the verbs left ------------------------------------------------

check_files() {
    local v dir="${MANAGE_RESULT_DIR:-$ROOT/build/result}"
    for v in test functional pty valgrind coverage; do
        validate "$dir/$v.result" "$v" || fail "$v.result is not a valid result"
    done
    check_coverage "$ROOT" "$dir/coverage.result"
}

# check_coverage <project root> <coverage.result>: for each kind the project
# has (a tests/KIND directory), counters of that kind and one scope line; one
# tree of notes; as many suite lines as declared tests, so none ran twice.
check_coverage() {
    local root="$1" res="$2" kind declared ran lines
    [ -n "$(find "$root/build/_coverage" -name '*.gcno' -print -quit)" ] \
        || fail "build/_coverage holds no .gcno files"
    for kind in unit functional integration pty browser; do
        if [ ! -d "$root/tests/$kind" ]; then
            [ ! -d "$root/build/coverage/$kind" ] || fail "build/coverage/$kind exists for a kind the project lacks"
            continue
        fi
        if [ ! -d "$root/build/coverage/$kind" ] \
           || [ -z "$(find "$root/build/coverage/$kind" -name '*.gcda' -print -quit)" ]; then
            fail "build/coverage/$kind holds no .gcda counters"
        fi
        lines="$(awk -v k="$kind" '$1 == "scope:" && $2 == k && $3 == "build/coverage/" k { n++ } END { print n + 0 }' "$res")"
        [ "$lines" -eq 1 ] || fail "coverage.result has $lines scope lines of $kind"
    done
    declared="$(awk '/^project_test\(/ { n++ } END { print n + 0 }' "$root/tests/CMakeLists.txt")"
    ran="$(awk '/^suite: / { n++ } END { print n + 0 }' "$res")"
    [ "$ran" -eq "$declared" ] || fail "coverage ran $ran suites, $declared tests are declared"
}

# --- the self-test -----------------------------------------------------------

self_test() {
    local tmp
    mkdir -p "$ROOT/build/_selftest"
    tmp="$(mktemp -d "$ROOT/build/_selftest/check-result-$$-XXXXXX")"
    case "$tmp" in "$ROOT/build/_selftest/check-result-"*) ;; *) echo "ERROR: unsafe path: '$tmp'" >&2; exit 1 ;; esac
    # shellcheck disable=SC2064
    trap "cleanup_tmp '$tmp'" EXIT

    # A good file passes the validator; every defect below makes it fail.
    cat > "$tmp/good.result" <<'EOF'
format: manage-result/1
verb: test
commit: abc1234
started: 2026-10-27T10:00:00Z
seconds: 3
exit: 0
status: pass
suites: 2
assertions: 15
failed: 0
suite: one pass 10 0 1
suite: two pass 5 0 2
EOF
    validate "$tmp/good.result" test 2>> "$tmp/validate.err" || fail "validator rejects a good file"
    mutate() {  # mutate <what> <sed expression>
        sed "$2" "$tmp/good.result" > "$tmp/bad.result"
        if validate "$tmp/bad.result" test 2>> "$tmp/validate.err"; then fail "validator accepts: $1"; fi
    }
    mutate "status running" 's/^status: pass/status: running/'
    mutate "exit 0 with status fail" 's/^status: pass/status: fail/'
    mutate "exit 1 with status pass" 's/^exit: 0/exit: 1/'
    mutate "wrong suites count" 's/^suites: 2/suites: 3/'
    mutate "wrong assertion sum" 's/^assertions: 15/assertions: 16/'
    mutate "pass suite with 0 assertions" 's/^suite: two pass 5 0 2/suite: two pass 0 0 2/; s/^assertions: 15/assertions: 10/'
    mutate "a failed suite under status pass" 's/^suite: two pass 5 0 2/suite: two fail 5 1 2/; s/^failed: 0/failed: 1/'
    mutate "wrong format" 's/manage-result\/1/manage-result\/2/'
    mutate "wrong verb" 's/^verb: test/verb: pty/'
    mutate "duplicate suite" 's/^suite: two /suite: one /'
    mutate "suite name with space" 's/^suite: two pass/suite: tw o pass/'
    mutate "missing header key" '/^seconds:/d'
    mutate "not key: value" 's/^seconds: 3/seconds/'
    if validate "$tmp/missing.result" test 2>> "$tmp/validate.err"; then fail "validator accepts a missing file"; fi

    # The runner: fake suites in a fake build tree, run through manage.sh's
    # own functions (sourced, not executed).
    local fake="$tmp/build" bin="$tmp/build/tests/unit/bin"
    mkdir -p "$bin" "$tmp/result"
    cat > "$bin/s_pass" <<'EOF'
#!/bin/sh
# The result file must say "running" while a suite runs, never an old pass.
if grep -q '^status: running' "$RESULT_FILE_UNDER_TEST"; then echo seen > "$RESULT_MARKER"; fi
printf 'Assertions run:   5\nAssertions failed:0\n'
EOF
    cat > "$bin/s_fail" <<'EOF'
#!/bin/sh
printf 'Assertions run:   4\nAssertions failed:2\n'
exit 1
EOF
    cat > "$bin/s_style2" <<'EOF'
#!/bin/sh
echo "7 assertions, 0 failed"
EOF
    cat > "$bin/s_crash" <<'EOF'
#!/bin/sh
kill -SEGV $$
EOF
    # Never ends by itself: nobody writes the FIFO, only the suite timeout ends it.
    mkfifo "$tmp/never"
    cat > "$bin/s_slow" <<EOF
#!/bin/sh
: < "$tmp/never"
EOF
    cat > "$bin/s_skip" <<'EOF'
#!/bin/sh
printf 'Assertions run:   3\nAssertions failed:0\n'
exit 77
EOF
    cat > "$bin/s_nocount" <<'EOF'
#!/bin/sh
echo "all fine"
EOF
    chmod +x "$bin"/s_*

    export MANAGE_SOURCE_ONLY=1 MANAGE_RESULT_DIR="$tmp/result" MANAGE_SUITE_TIMEOUT=2
    export RESULT_FILE_UNDER_TEST="$tmp/result/test.result" RESULT_MARKER="$tmp/marker"
    # A stale pass that a dead run must not leave behind.
    cp "$tmp/good.result" "$tmp/result/test.result"
    local rc=0
    ( # shellcheck disable=SC1091
      source "$ROOT/manage.sh"
      result_begin test
      SUITE_FILTER=""
      run_suites "" "$fake" unit ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -ne 0 ] || fail "runner: exit 0 though suites failed"
    [ -f "$tmp/marker" ] || fail "runner: result file was not 'running' while a suite ran"
    local res="$tmp/result/test.result" want
    validate "$res" test 2>> "$tmp/validate.err" || fail "runner: the file written is not valid ($(cat "$tmp/run.out" | tail -n 3))"
    grep -q '^status: fail' "$res" || fail "runner: status is not fail"
    grep -q '^exit: 1$' "$res" || fail "runner: exit is not 1"
    for want in "s_pass pass 5 0" "s_fail fail 4 2" "s_style2 pass 7 0" "s_crash crash 0 0" \
                "s_slow timeout 0 0" "s_skip fail 3 1" "s_nocount fail 0 1"; do
        grep -q "^suite: ${want} [0-9]*$" "$res" || fail "runner: no line 'suite: $want' in $res"
    done
    grep -q '^suites: 7$' "$res" || fail "runner: suites is not 7"
    grep -q '^assertions: 19$' "$res" || fail "runner: assertions is not 19"

    # Only passing suites: pass, exit 0.
    local pass="$tmp/pbuild/tests/unit/bin"
    mkdir -p "$pass"
    cp "$bin/s_pass" "$bin/s_style2" "$pass/"
    rc=0
    ( source "$ROOT/manage.sh"
      result_begin test
      SUITE_FILTER=""
      run_suites "" "$tmp/pbuild" unit ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -eq 0 ] || fail "runner: exit $rc for passing suites"
    validate "$res" test 2>> "$tmp/validate.err" && grep -q '^status: pass' "$res" || fail "runner: passing suites give no valid pass file"

    # -R selects suites by regex.
    ( source "$ROOT/manage.sh"
      result_begin test
      SUITE_FILTER="^s_style2$"
      run_suites "" "$tmp/pbuild" unit ) > "$tmp/run.out" 2>&1 || true
    grep -q '^suites: 1$' "$res" || fail "runner: -R did not select one suite"

    # The queue runs suites at the same time: two suites meet on a FIFO (each
    # open blocks until the other side opens), which a serial run can never
    # give (a timeout).  JOBS=1 is the proof the check can fail.
    local par="$tmp/qbuild/tests/unit/bin"
    mkdir -p "$par"
    mkfifo "$tmp/meet"
    local side redirect
    for side in q_a q_b; do
        redirect=">"
        [ "$side" = q_b ] && redirect="<"
        cat > "$par/$side" <<EOS
#!/bin/sh
: $redirect "$tmp/meet"
printf '=== output of $side\\nAssertions run:   1\\nAssertions failed:0\\n'
EOS
    done
    chmod +x "$par"/q_*
    rc=0
    ( source "$ROOT/manage.sh"
      result_begin test
      SUITE_FILTER=""
      SUITE_TIMEOUT=60
      JOBS=2 run_suites "" "$tmp/qbuild" unit ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -eq 0 ] || fail "queue: two suites that need each other did not run at once ($(tail -n 3 "$tmp/run.out"))"
    grep -q '^suites: 2$' "$res" && grep -q '^suite: q_a pass 1 0 ' "$res" && grep -q '^suite: q_b pass 1 0 ' "$res" \
        || fail "queue: the result file does not list both suites in order"
    grep -q -- ', 2 workers ---$' "$tmp/run.out" || fail "queue: JOBS=2 did not give 2 workers ($(grep -- '^---' "$tmp/run.out"))"
    # A value out of the range takes the allowed end value (1); MANAGE_JOBS is not read.
    [ "$( JOBS=0 bash -c 'source "$1/manage.sh"; echo "$JOBS"' _ "$ROOT" )" = 1 ] \
        || fail "queue: JOBS=0 did not become 1 worker"
    rc=0
    ( source "$ROOT/manage.sh"
      result_begin test
      SUITE_FILTER=""
      JOBS=1 run_suites "" "$tmp/qbuild" unit ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -ne 0 ] || fail "queue: one worker ran two suites that need each other (the check cannot fail)"

    # NAME arguments: a fake kind with two suites of two tests each.
    local nbin="$tmp/nbuild/tests/unit/bin" s
    mkdir -p "$nbin"
    for s in n_one n_two; do
        cat > "$nbin/$s" <<'EOS'
#!/bin/sh
if [ "$1" = -l ]; then printf 'test_a\ntest_b\n'; exit 0; fi
if [ "$1" = -x ]; then shift; else set -- test_a test_b; fi
for t in "$@"; do echo "  $t PASS (1 checks)"; done
printf 'Assertions run:   %d\nAssertions failed:0\n' $#
EOS
    done
    chmod +x "$nbin"/n_*
    # The names are read from sources: a fake tree that declares the same two
    # suites, in the shapes the real ones use (a nested table is not a suite's).
    local nsrc="$tmp/nsrc"
    mkdir -p "$nsrc/tests/unit" "$nsrc/tests/other"
    cat > "$nsrc/tests/CMakeLists.txt" <<'EOS'
# project_test(unit commented SOURCES unit/none.c)
project_test(unit n_one SOURCES unit/n_one.c LIBS x)
project_test(unit n_two SOURCES unit/n_two.c other/n_two_more.c TIMEOUT 5)
project_test(pty  p_one SOURCES unit/n_one.c)
EOS
    cat > "$nsrc/tests/unit/n_one.c" <<'EOS'
int main(void) {
    static const TestCase tests[] = {
        TEST_CASE(test_a),
        TEST_CASE(test_b),
    };
}
EOS
    cat > "$nsrc/tests/unit/n_two.c" <<'EOS'
void f(void) {
    static const TestCase inner[] = { TEST_CASE(not_a_suite_test) };
}
int main(void) {
    static const TestCase tests[] = {
        TEST_CASE(test_a),
    };
}
EOS
    cat > "$nsrc/tests/other/n_two_more.c" <<'EOS'
static const TestCase tests[] = {
    TEST_CASE(test_b)
};
EOS
    cp "$tmp/good.result" "$res"
    # named <NAME...>: run_label on the fake tree, without a build.
    named() {
        ( source "$ROOT/manage.sh"
          # --list must reach neither a build nor a test program.
          build_debug_into() { echo "build_debug_into called" >&2; return 1; }
          [ "${1:-}" = --list ] || build_debug_into() { :; }
          SCRIPT_DIR="$tmp/nsrc"
          BUILD_DIR_TEST="$tmp/nbuild"
          run_label test unit "$@" ) > "$tmp/run.out" 2> "$tmp/usage.err"
    }
    expect_named() {  # expect_named <passed> <NAME...>
        local want="$1" got=0
        shift
        named "$@" || got=$?
        [ "$got" -eq 0 ] && grep -qx "named run: $want passed, 0 failed" "$tmp/run.out" \
            || fail "named run '$*': exit $got, $(tail -n 2 "$tmp/run.out")"
    }
    expect_named 2 n_one
    expect_named 1 n_two:test_b
    expect_named 2 test_a
    expect_named 4 'n_*'
    expect_named 2 '*:test_b'
    expect_named 3 n_one n_two:test_a
    # Even with the built programs gone, --list answers, and leaves no build*/.
    mv "$nbin" "$tmp/nbin-away"
    named --list || fail "--list failed: $(cat "$tmp/usage.err")"
    mv "$tmp/nbin-away" "$nbin"
    [ ! -e "$tmp/nsrc/build" ] || fail "--list left a build directory"
    [ "$(tr '\n' ' ' < "$tmp/run.out")" = "n_one n_one:test_a n_one:test_b n_two n_two:test_a n_two:test_b " ] \
        || fail "--list printed: $(tr '\n' ' ' < "$tmp/run.out")"
    rc=0
    named n_one no_such || rc=$?
    [ "$rc" -eq 2 ] || fail "unknown name exits $rc, not 2"
    grep -qx 'n_two:test_b' "$tmp/usage.err" || fail "unknown name: the names are not listed"
    cmp -s "$res" "$tmp/good.result" || fail "a named run changed the result file"

    # No suite at all (a build that produced nothing): error, never pass.
    rc=0
    ( source "$ROOT/manage.sh"
      result_begin test
      exit 0 ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -ne 0 ] || fail "runner: exit 0 with no suite"
    grep -q '^status: error' "$res" || fail "runner: no suite is not status error"

    # A verb that dies before any suite (a failed build): error, its code kept.
    rc=0
    ( source "$ROOT/manage.sh"
      result_begin test
      exit 3 ) > "$tmp/run.out" 2>&1 || rc=$?
    [ "$rc" -eq 3 ] || fail "runner: exit code 3 became $rc"
    grep -q '^status: error' "$res" && grep -q '^exit: 3$' "$res" || fail "runner: failed build is not status error, exit 3"
    unset MANAGE_SOURCE_ONLY MANAGE_RESULT_DIR MANAGE_SUITE_TIMEOUT

    self_test_coverage "$tmp"

    # An unknown verb prints the usage and exits 2; help exits 0.
    rc=0
    "$ROOT/manage.sh" no-such-verb > /dev/null 2> "$tmp/usage.err" || rc=$?
    [ "$rc" -eq 2 ] || fail "unknown verb exits $rc, not 2"
    grep -q '^Usage:' "$tmp/usage.err" || fail "unknown verb: usage is not on stderr"
    "$ROOT/manage.sh" help > /dev/null || fail "help does not exit 0"
}

# The coverage verb on a small fake project with real gcc counters: each
# suite runs once, each kind's counters stay apart, the unions are per line,
# a low figure does not fail the verb and a failing suite does.
self_test_coverage() {
    local p="$1/cov" kind log="$1/cov/ran.log" res rc before
    mkdir -p "$p/src" "$p/tests/unit" "$p/tests/pty" "$p/main"
    printf 'int a(void)\n{\n    return 1;\n}\nint b(void)\n{\n    return 2;\n}\nint c(void)\n{\n    return 3;\n}\n' > "$p/src/lib.c"
    printf 'project_test(unit u_a)\nproject_test(pty p_b)\n' > "$p/tests/CMakeLists.txt"
    # The unit suite calls a() only, the pty suite b() only; nothing calls c().
    for kind in unit:a pty:b; do
        cat > "$p/main/${kind%:*}.c" <<EOS
#include <stdio.h>
#include <stdlib.h>
int ${kind#*:}(void);
int main(void)
{
    FILE *f = fopen("$log", "a");
    if (!f) return 1;
    fprintf(f, "${kind%:*}\\n");
    fclose(f);
    ${kind#*:}();
    puts("1 assertions, 0 failed");
    return getenv("FAKE_FAIL") ? 1 : 0;
}
EOS
    done
    res="$p/result/coverage.result"
    # fake_coverage: run_coverage with the fake project as the tree.
    fake_coverage() {
        ( export MANAGE_SOURCE_ONLY=1 MANAGE_RESULT_DIR="$p/result"
          # shellcheck disable=SC1091
          source "$ROOT/manage.sh"
          SCRIPT_DIR="$p"
          BUILD_DIR_COVBUILD="$p/build/_coverage"
          BUILD_DIR_COVERAGE="$p/build/coverage"
          BUILD_DIR_COVREPORT="$p/build/_covreport"
          build_coverage() {
              local k s o="$BUILD_DIR_COVBUILD/obj"
              mkdir -p "$o" "$BUILD_DIR_COVBUILD/tests/unit/bin" "$BUILD_DIR_COVBUILD/tests/pty/bin"
              gcc --coverage -c "$p/src/lib.c" -o "$o/lib.o" || return 1
              for s in unit:u_a pty:p_b; do
                  k="${s%:*}"
                  gcc --coverage -c "$p/main/$k.c" -o "$o/$k.o" &&
                  gcc --coverage "$o/$k.o" "$o/lib.o" -o "$BUILD_DIR_COVBUILD/tests/$k/bin/${s#*:}" || return 1
              done
          }
          run_coverage ) > "$p/run.out" 2>&1
    }
    rc=0
    fake_coverage || rc=$?
    if [ "$rc" -ne 0 ]; then
        cat "$p/run.out" >&2
        fail "coverage: a low figure failed the verb (exit $rc)"
        return 0
    fi
    [ "$(sort "$log" | tr '\n' ' ')" = "pty unit " ] || fail "coverage: not every suite ran once: $(tr '\n' ' ' < "$log")"
    validate "$res" coverage || fail "coverage: invalid result file"
    # lib.c has 6 instrumented lines, 2 per function.
    grep -qx 'scope: unit build/coverage/unit 2 6' "$res" || fail "coverage: unit scope: $(cat "$res")"
    grep -qx 'scope: pty build/coverage/pty 2 6' "$res" || fail "coverage: pty scope: $(cat "$res")"
    grep -qx 'Line coverage of src/, union: 4 of 6 lines' "$p/run.out" || fail "coverage: the union is not 4 of 6"
    before="$fails"
    check_coverage "$p" "$res"
    [ "$fails" -eq "$before" ] || fail "coverage: the check rejects a good run"
    # The check can fail: a suite listed twice.
    { cat "$res"; awk '/^suite: / { print; exit }' "$res"; } > "$p/twice.result"
    if ( check_coverage "$p" "$p/twice.result"; [ "$fails" -eq "$before" ] ) 2> "$p/check.err"; then
        fail "coverage: the check accepts a suite that ran twice"
    fi
    rc=0
    FAKE_FAIL=1 fake_coverage || rc=$?
    [ "$rc" -ne 0 ] && grep -q '^status: fail' "$res" || fail "coverage: failing suites did not fail the verb"
}

cleanup_tmp() {
    local d="$1"
    case "$d" in "$ROOT/build/_selftest/check-result-"*) ;; *) return 0 ;; esac
    ( cd "$d" && rm -rf build pbuild qbuild nbuild nsrc result cov )
    rm -f "$d/good.result" "$d/bad.result" "$d/missing.result" "$d/run.out" \
          "$d/usage.err" "$d/marker" "$d/validate.err" "$d/meet" "$d/never"
    rmdir "$d"
}

case "${1:-}" in
    --self-test) self_test ;;
    "") check_files ;;
    *) echo "usage: check-result.sh [--self-test]" >&2; exit 2 ;;
esac

if [ "$fails" -ne 0 ]; then
    echo "check-result: $fails check(s) failed" >&2
    exit 1
fi
echo "check-result: ok"
