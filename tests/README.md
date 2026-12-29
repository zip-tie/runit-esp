# Testing the firmware

These rules hold for every test of runit-esp. The harness that runs a module's tests on a PC is described in
[host/README.md](host/README.md), the whole firmware's tests in an emulator in [qemu/README.md](qemu/README.md).

```sh
python tests/host/run.py             # every suite, both targets
python tests/host/run.py timer -k wrap
```

## What a test is for

A test proves that a module's logic does what its `<module>.md` says. It runs the real code, through the module's public
API, and checks what the module does: return values, output, state that the API shows, messages sent, log lines,
memory. It does not check how the module does it: which private function ran, or in what order its statics changed.
A test that still passes when the logic is broken is worse than no test.

## FIRST

- **Fast.** A suite runs in seconds. Nothing waits for real time: time is the kernel's tick and moves only when the
  test moves it (`host_ms`, `host_ticks`). No `sleep`, no polling loops.
- **Independent.** A test passes alone (`-k <name>`), first or last. It never relies on what an earlier test left.
  The harness resets its own state before every test (log, heap faults, random numbers, restart, interrupt flag). The
  code under test is not reset: a test file is one boot of it, so a test that changes module state puts it back, and
  every task a test makes ends within that test.
- **Repeatable.** Same result every run, on every machine. Randomness is seeded (`esp_random` gives the same sequence
  every test, `host_random_push` gives exact values); there is no wall clock and no network.
- **Self-validating.** A test passes or fails by its assertions alone. Nobody reads its output to decide.
- **Timely.** A test is written with the change it covers, in the same commit. A fixed bug gets a regression test
  that fails without the fix.

## How to write one

- **One behaviour per test**, named `test_<unit>_<behaviour>[_when_<condition>]`:
  `test_ringbuf_send_times_out_when_full`. The name says what fails when it fails.
- **Arrange, act, assert**, in that order, separated by a blank line. One act per test.
- **Literal expected values**, worked out from the spec, not computed with the code under test:
  `TEST_ASSERT_EQUAL_size_t(24, max)`, not `TEST_ASSERT_EQUAL(size / 2 - 8, max)` copied from the implementation.
  Say in a comment where a non-obvious value comes from.
- **Boundaries and error paths** are tested, not only the good path: zero, one, the limit, one past it, a full buffer,
  a timeout, a failed allocation (`host_heap_fail_after`), malformed input from the wire.
- **Assert outcomes, precisely.** `TEST_ASSERT_EQUAL` with the exact value, not `TEST_ASSERT_TRUE(x != 0)`. Compare
  memory with `TEST_ASSERT_EQUAL_MEMORY`, check that nothing leaks with `TEST_ASSERT_NO_LEAK`, and that an error was
  reported with `TEST_ASSERT_LOGGED`. A returned error is checked with `TEST_ASSERT_ERR_IS` and the others of
  `host_err.h`, reported errors are read with `host_reports.h` and published events with `host_events.h`, not with a
  helper, a sink or a listener of the file's own.
- **Expected failures are tested too.** Code that must assert or restart is run in `HOST_EXPECT_FAIL` or
  `HOST_EXPECT_RESTART`.
- **Fakes only at the platform boundary.** Firmware modules are tested together with the real modules they use. A fake
  stands in only for hardware, ESP-IDF drivers or the network, in the suite's `host_test/` folder, and it records what
  it was asked so the test can check it.
- **No test code in production code.** No `#ifdef HOST_TEST`, no hooks, no functions that exist for tests. If a module
  cannot be tested through its API, its API is the thing to fix.
- **Assertions run in the test's thread.** A task made by a test must not call `TEST_ASSERT_*`: it records what it
  saw in a static, and the test asserts after `host_idle()`. A task can call `host_fail()`; that ends the executable.
- **Every wait has a timeout**, as in the firmware. A test that waits forever fails after a minute of ticks.

## Where tests live

- A component's tests are in its own `host_test/` folder, beside its code: `components/<layer>/<name>/host_test/`, with
  a `host_test.json` manifest and one or more `test_*.c` files. A suite is named after its component's folder.
- `components/vm/vm_blocks/host_test/` holds the block tests: the component's `GLOB_RECURSE` reads only `core/`,
  `device-contract/` and `device-custom-block/`, so a `host_test/` there is never built into the firmware.
- `tests/host/` is the harness: ESP-IDF and FreeRTOS on a PC, and `run.py`. Its own tests are in
  `tests/host/host_test/`.
- `tests/qemu/` runs the real firmware image in Espressif's QEMU: the tasks' stacks, a restart and, on request, the update
  ([qemu/README.md](qemu/README.md)). FIRST holds there but for real time: the emulator runs in it.
- `tests/tools/` holds the tests of the descriptor tools and of the tool for packages, in Python:
  `python -m unittest discover -s tests/tools`. Each makes a small source tree of its own. The tests that build a package
  need its kit (`tools/package/package.py kit`, after a firmware build) and are skipped without it.

## Targets and pointer sizes

Every suite builds against the firmware's real `config/sdkconfig.<target>` and `config/runit.config`, so its limits are
the board's. A test takes a size or a time from its `CONFIG_` option, never as a number: it then holds for any value of
the option. Add a `variants` entry to a manifest to run a suite for both targets. The board has 4-byte pointers and a
PC 8-byte ones; code must work with both (AGENTS.md). On Linux, `run.py --m32` builds for 4-byte pointers.

## Review checklist

- Does every test fail when the logic it covers is broken? Break the code on purpose once, and watch it fail.
- Are the expected values literals that come from the spec?
- Are the error paths and the limits covered?
- Does it pass alone (`-k`) and in the whole suite, on both targets?
- No sleeps, no real time, no unseeded randomness, no test-only code in production sources?

Coverage (`run.py --coverage`) shows what no test reaches. It is a guide for what to test next, not a target.
