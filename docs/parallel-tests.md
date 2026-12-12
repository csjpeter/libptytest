# Parallel test runs: the work queue and what shares nothing

`manage.sh` runs the suites of `test`, `functional`, `pty`, `valgrind` and
`coverage` through one work queue (`run_suites`): one item is one suite (one
file of `build/tests/<category>/bin/`), `MANAGE_JOBS` workers (default
`nproc`) each take the next item, run it with its output in a file of its
own and append the whole file to the console under one lock. The result
file lists the suites in the serial order. Nothing needs the devboard.
`MANAGE_JOBS=1` is the serial run.

The `scripts` step of `check` runs its independent checks through a queue of
the same width, each with its own output and scratch directory
(`build/_selftest/`).  Timing tests and every start of a PTY child wait for a
quiet machine (`wait_for_quiet_machine()`, `test_pty_run()`).  The waits of a
suite share one budget of 300 s, below the suite timeout (600 s, and 480 s in
`tests/CMakeLists.txt`).

## Suites that need a real process or a shared resource

| suite | real process | shared resource | verdict |
|---|---|---|---|
| unit/test_screen, unit/test_inspect, unit/test_wait, unit/test_quiet | none (in-process emulator) | none | parallel |
| pty/test_session, pty/test_render | the `pty-fixture` helper, `cat`, `sh`, `sleep` on a private PTY | none | parallel |
| pty/test_tiny_menu | the `tiny-menu` helper on a private PTY | none | parallel |
| functional/test_api | the `pty-fixture` helper on a private PTY | none | parallel |

Every suite opens its own PTY pair (`posix_openpt`), so the children are the
suite's own. No suite uses a service, a socket, a port or a system facility,
so no suite carries a resource mark. `queue_needs` in `manage.sh` is where one
would be added (`needs: NAME`): the queue then holds a lock of that name.

## Independence

- No network: there is no port to collide on.
- Scratch files: `PTY_TEST_TMPDIR` plus the pid in the name
  (`linger-<tag>-<pid>`); the evidence directory of a failed assertion is
  `evidence-<pid>` under it.
- The run directory of a suite is `build/<tree>/tests`; no suite writes there.
- No order dependence: a suite starts no other, reads no file of another.
- No wall clock dependence: every wait is a condition with a deadline
  (`pty_sync.c`), not a fixed sleep.

## Measured (PTY-44, 8 cores, three runs each, wall seconds, same machine)

| verb | `MANAGE_JOBS=1` | `MANAGE_JOBS=8` (3 runs) |
|---|---|---|
| test | 1.28 | 1.28, 1.26, 1.34 |
| pty | 3.65 | 2.70, 2.70, 2.78 |
| functional | 1.51 | 1.43, 1.49, 1.51 |

The suites, names, assertion counts and verdicts were equal in all runs.
`tools/check-result.sh --self-test` also proves the queue runs at once (two
suites that wait for each other pass with two workers, fail with one).
