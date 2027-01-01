# CLAUDE.md

Guidance for Claude Code working in this repository.

## Policies first

Index of every policy: `../policies/README.md`. Change flow: `../policies/change-flow-model.md` (a ticket, a branch named exactly after its key, the key in each commit message; a finished ticket goes to `READY` and the owner closes). Never write into `policies/`; file a ticket under the owning key instead.

This project follows the workspace policies in `../policies/` — read them
before changing build, test or packaging behaviour, and re-read them
regularly: they change. They are never edited from here (see
`policies/project-boundaries-model.md`); a disagreement is reported to the
human.

- `manage-sh-model.md` — the `manage.sh` verbs and what they mean
- `testing-model.md` — test kinds, "a test must be able to fail", floors,
  timeouts, no suppressed errors
- `packaging-and-release-model.md` — CPack only, one version source,
  lintian clean, man pages, `umask 022`
- `project-boundaries-model.md` — write only inside this directory; working
  files under `build/`

## Commands

```bash
./manage.sh test       # unit tests (ASAN + UBSan) — run most often; suites run through a work queue, MANAGE_JOBS workers (default nproc), docs/parallel-tests.md
./manage.sh pty        # PTY tests (ASAN + UBSan)
./manage.sh functional # functional tests: public API, real child, real PTY
./manage.sh functional-coverage # every exported function/macro has a row in docs/functional-coverage.md
./manage.sh result-format # (part of check-deep) self-test of the suite runner and the result file, then build/result/*.result and build/coverage/<kind>
./manage.sh check      # QA 1: scripts (version, tag-build-test, timing-log, test-base-check, qa-levels-test, in a queue; no static check), unit, pty, functional, package (+lintian), consumer, package-output; no valgrind/coverage; a docs-only diff skips the suites
./manage.sh check-deep # QA 2: unit, pty, functional, valgrind, coverage, result-format, static-full (run by the checker agent, not per ticket)
./manage.sh static     # every static check, each to its end (licence, private-names, functional-coverage, test-bins, test-sleeps, code-quality; the merge gate runs it first); check runs none
./manage.sh code-quality # (part of static) devboard-cli code-quality; code-quality.allow only shrinks, a finding leaves only by fixing the code
./manage.sh static-full # (part of check-deep) the full analysis; fails when the allow file grew since the last green check-deep
./manage.sh test test_screen:test_utf8               # one test
```

`test`, `functional`, `pty`, `valgrind` and `coverage` run the built suites
themselves (`run_suites` in `manage.sh`, no ctest) and write
`build/result/<verb>.result` (policies/manage-sh-model.md).  `test`, `pty` and
`functional` take names (`SUITE`, `SUITE:TEST`, a test, globs; `--list` prints
them; `-R REGEX` selects suites); a named run writes no result file. `coverage` runs every suite once on the instrumented tree
`build/_coverage`, leaves each kind's raw counters in `build/coverage/<kind>/` and holds no threshold. `tools/check-result.sh`
holds the self-test.

Tests are declared one per line in `tests/CMakeLists.txt` as
`project_test(<category> <name> SOURCES ...)` and built into
`build/tests/<category>/bin/<name>`; helpers go to `.../helpers/`.
`tools/check-test-bins.sh` fails a build where the two sets differ
(policies/testing-model.md).

## Architecture

- `include/ptytest.h` — the whole public API; `include/pty_assert.h` — macros.
- `src/pty_session.c` — PTY + child lifecycle, input, screen inspection.
- `src/pty_sync.c` — reading the master, every wait (condition + deadline).
- `src/pty_screen.c` — the terminal emulator (byte state machine, cell grid).
- `src/pty_compare.c` — region text/style comparison and the explaining report.
  A new kind of difference gets a note there, a unit test in
  `tests/unit/test_inspect.c`, and a line in `pty_region_compare.3`.
  It reaches no poll, clock or file: `pty_wait_region*` wait through the
  session's wait port (`s->wait_until`, set to `pty_wait_until` by `pty_open`).
- The shared library exports only `PTYTEST_API` symbols (hidden visibility);
  unit tests link the static library to reach `pty_internal.h`.

## Rules specific to this project

- **Every public function and assertion macro has a row in
  `docs/functional-coverage.md`** naming the functional test that drives it
  (`tests/functional` or `tests/pty`); `tools/check-functional-coverage.sh`
  fails otherwise. A new capability brings its row and test in the same commit.

- **The emulator's limits are the tests' limits.** Any sequence added to or
  dropped from `pty_screen.c` is added to or dropped from the EMULATOR section
  of `man/man7/libptytest.7`, with a unit test in `tests/unit/test_screen.c`
  that fails if it is mis-handled.
- **Every public function has a man page**, and the page matches the header.
  A new function goes into `man/man3/`, `libptytest.3` and the alias list in
  `CMakeLists.txt`.
- The ABI is versioned by `SOVERSION` = the series (`MAJOR.MINOR` while the
  major is 0, else `MAJOR`; `ptytest_series()`), which also names the packages
  (`libptytest0.1`, `libptytest0.1-dev`) and every `-dev` path. Removing or
  changing an exported function's signature is a break: a new series, and the
  owner's decision.
- **Every source file and script has the four-line header** (SPDX tag,
  copyright, `Created:` date, purpose); `./manage.sh licence` checks it.
- Source, comments and documentation are in English.
- No test measures time, waits for a quiet machine or gives a wait a limit of
  its own: pass `TEST_NO_LIMIT`; `0` or `TEST_LIMIT_MS` only where the library's
  limit is what is tested (policies/test-strategies-model.md).  No sleep in
  test code outside `tests/common/test_helpers.h` (`./manage.sh test-sleeps`);
  scratch files of the check scripts go under `build/_selftest/`.
- C11, no external test framework, no dependencies beyond libc (+ libutil).
