# Host test harness

Runs the firmware's C code on a PC: real FreeRTOS headers over a kernel model, a cooperative scheduler in which
firmware tasks really run, and stand-ins for the parts of ESP-IDF that firmware modules use. The rules for writing
tests are in [../README.md](../README.md).

## Requirements

gcc with C23 (`-std=gnu23`, gcc 14 or later) and Python 3.9 or later, nothing else: Unity and fake-freertos are in
`vendor/`, and ESP-IDF is not needed.

| System | Install | What runs |
|---|---|---|
| Windows | `winget install BrechtSanders.WinLibs.POSIX.UCRT` (MinGW-w64 with posix threads), and Python | every suite, `--coverage` |
| Linux (Debian, Ubuntu, WSL) | `sudo apt install gcc python3 gcc-multilib` | everything: also `--sanitize` and `--m32` |
| either, for coverage reports | `pipx install gcovr` (8 or later; or pip in a venv) | `gcovr --root . --merge-mode-functions=separate build_host` after `--coverage` |

- The MinGW build must be the posix-threads one: the scheduler runs each task on a pthread.
- `gcc-multilib` is only for `--m32`, which builds with 4-byte pointers, as on the board. MinGW has no `-m32` and no
  sanitizers, so run these on Linux; on Windows, WSL is enough.
- After a test change, run the suites on both pointer sizes before committing: `run.py` on Windows or Linux, and
  `run.py --m32` on Linux.
- `--coverage` writes gcov data into `build_host/`; gcovr (8 or later) makes the report, run from `runit-esp/`. A
  source built by several suites or variants (`errors.c` with other options) has its functions on other lines in each:
  `--merge-mode-functions=separate` keeps them apart, which gcovr otherwise refuses. Ubuntu's own gcovr 7.2 does not
  read GCC 15's data: install it with pipx.
- clangd in the tests needs the workspace's `--query-driver` to cover the host gcc (`**/gcc*`, `runit.code-workspace`).

Tested with WinLibs gcc 16.2 (UCRT, posix threads) and Python 3.11 on Windows 11, and gcc 15.2 and Python 3.14 on
Ubuntu 26.04 (WSL).

## Running

From `runit-esp/`:

```sh
python tests/host/run.py                    # every suite, every variant
python tests/host/run.py timer errors       # the suites named
python tests/host/run.py -k wrap -k full    # only tests whose name contains one of these
python tests/host/run.py --list             # suites, variants and tests, without building
```

| Option | Meaning |
|---|---|
| `--variant NAME` | run only this variant (repeatable) |
| `-j N` | parallel compile and run jobs (default: CPU count) |
| `--timeout S` | seconds one executable may run (default 60) |
| `-v`, `--verbose` | show commands and every test's output |
| `--strict` | an ignored test fails the run |
| `--sanitize` | AddressSanitizer and UBSan (Linux; MinGW has neither) |
| `--coverage` | gcov data in `build_host/` |
| `--m32` | 4-byte pointers, like the board (Linux with multilib) |
| `--cc CC` | the compiler (default: `$CC` or `gcc`) |

Each test file becomes one executable. Objects are kept in `build_host/` (ignored by git) and rebuilt only when a
source, a header it includes or a flag changes, or when a header is added to or taken from an include folder (it
may hide another one). The harness and the vendored code are built once per variant; a
suite's sources, fakes and tests are built in its own folder, because another suite builds the same source with other
include folders. The exit code is 0 only when every test passed.

Every run also writes `build_host/compile_commands.json`, which clangd reads for `tests/host/` and every `host_test/`
(`.clangd`); the workspace's `--query-driver` covers the host gcc, so clangd finds its system headers.

## Suites

A suite is a `host_test/` folder with a `host_test.json`. run.py finds every `host_test/host_test.json` in `components/` and `packages/`,
and `tests/host/host_test/` (the harness's own suite, named `host`). Every key is optional:

```json
{
  "sources":  ["timer.c", "esp/timer_esp.c"],
  "includes": ["include"],
  "deps":     ["errors"],
  "support":  ["fake_board_time.c"],
  "tests":    ["test_timer.c"],
  "defines":  {"MY_OPTION": "4", "OTHER": null},
  "cflags":   [],
  "target":   "esp32s3",
  "config":   {"CONFIG_ERRORS_INFO": "y"},
  "timeout":  120,
  "slow":     ["test_timer_wrap.c"],
  "variants": {"s3": {"target": "esp32s3"}, "esp32": {"target": "esp32", "defines": {"X": "1"}},
               "small": {"config": {"CONFIG_ERRORS_POOL_BLOCKS": "8"}}}
}
```

- `sources` and `includes` are relative to the component's folder; `support` and `tests` to `host_test/`.
- `tests` defaults to every `test_*.c` of `host_test/`.
- `deps` names other suites whose `sources`, `includes` and `support` are built with this one, with their own `deps`,
  and whose `host_test/` folders are on the include path after the suite's own. A fake of what a dependency needs (for
  example `board_time` for `errors`) is written once, in that dependency's suite.
- `defines` with `null` undefines a name. A variant adds its `defines` and `cflags` to the suite's.
- `target` (default `esp32s3`) picks `config/sdkconfig.<target>`.
- `config` sets options of the components' `Kconfig.runit` otherwise than `config/runit.config` does, with values as
  that file writes them (`"y"`, `"n"`, `"8"`). A variant adds its `config` to the suite's. Use it to test code under
  another configuration, such as a pool size that changes the code's path; an option no `Kconfig.runit` has is an
  error.
- `timeout` is the seconds an executable of the suite may run when that is more than `--timeout`: for a test that
  walks the tick count a long way (to its wrap, for example), which takes the harness some tens of seconds.
- `slow` lists test files that `--sanitize` and `--coverage` do not run: one whose time goes into walking the tick
  count, which their instrumentation makes several minutes long. The run prints a `SKIP` line for each and counts them
  in its summary; the other modes run them.

## How a test executable runs

run.py writes a `main` for each test file. It runs every `void test_...(void)` of the file, in file order:
`host_reset()`, the file's `setUp()`, the test, then the file's `tearDown()` and `host_verify()`. A file may leave out
`setUp` and `tearDown`. The kernel and the code under test are not reset between tests: a file is one boot.

The build uses the firmware's warning flags (`-std=gnu23 -Wall -Wextra -Werror` and its exceptions) and `-D_GNU_SOURCE`.
`ESP_PLATFORM` is not defined. `sdkconfig.h` is generated from `config/sdkconfig.<target>` as ESP-IDF generates it, so
a bool that is set is 1 and one that is not set is not defined. `kconfig/<component>.h` is generated from
`config/runit.config` as `tools/runit_config.py` generates it, so a bool is always 1 or 0.

Linker sets (`linker_set.h`) work as on the board. MinGW sorts them by section name. On Linux, run.py links with a
script that defines each set's `_<set>_start` and `_<set>_end`; the sets come from the `SURROUND` of the components'
`.lf` fragments, as in the firmware's build. The sources that add entries are linked as objects, so none is dropped.
macOS has neither, so a suite with a linker set does not build there.

## The scheduler

`src/host_freertos.c`, controlled through `host_freertos.h`.

- Each task has a thread, but only one thread runs at a time and nothing runs by itself. A task runs when the test lets
  time pass (`host_idle`, `host_ticks`, `host_ms`) or when the test's own code waits for something.
- Within a pass, tasks run highest priority first, then in creation order. A task runs until it waits for something
  that is not there.
- Time moves only in the test's thread, one tick at a time. Kernel timers and `esp_timer` callbacks fire as it moves,
  in the test's thread.
- A wait ends when what it waits for is there, or when its timeout has passed. A `portMAX_DELAY` wait in the test's
  own code fails after 60 000 ticks with nothing.
- These fail the test, as they would crash or assert on the board: a wait inside a critical section or in an
  interrupt handler (`host_isr_set`); leaving a critical section that is not held; a critical section still held at
  the end of a test; a task function that returns; tasks that wake each other forever (`host_idle` gives up after
  100 000 passes); a failed `configASSERT` or C `assert()`; a call of `abort()` (a panic on the board). Run code
  that must fail so in `HOST_EXPECT_FAIL`.

| Call | Does |
|---|---|
| `host_idle()` | lets every task run until none can go on without time passing |
| `host_ticks(n)`, `host_ms(ms)` | time passes tick by tick, with `host_idle` before and after each |
| `host_ticks_pass(n)` | time jumps ahead with no task running; timers fire |
| `host_task_run(task)` | gives one task one turn, whatever its priority |
| `host_task_ended(task)` | whether a task has been deleted |
| `host_now_ms()` | the tick count in ms |
| `host_isr_set(bool)` | runs the test's code as an interrupt handler |

## ESP-IDF stand-ins

Each stand-in has ESP-IDF's names, types and values, and models only the behaviour the firmware depends on. Anything
else is added at the boundary of the suite that needs it, as a fake in its `host_test/` folder.

| Header | Model | Test controls |
|---|---|---|
| `freertos/*.h` | FreeRTOS V11.3.3 headers over fake-freertos, ESP-IDF's spinlocks and `xPortInIsrContext` | `host_freertos.h` |
| `freertos/ringbuf.h` | ESP-IDF v6.1's no-split ring buffer, step for step (8-byte headers, dummy item on a wrap); allow-split and byte buffers fail the test | through the heap |
| `esp_heap_caps.h` | internal pool (320 KiB) and, when `CONFIG_SPIRAM`, a SPIRAM pool (8 MiB); every block tracked, sizes counted in words; a double free fails the test. Plain `malloc` is not tracked | `host_heap_limit`, `host_heap_fail_after`, `host_heap_in_use`, `host_heap_blocks` |
| `esp_log.h` | level per tag and `*`, `esp_log_set_vprintf`, the board's line format; every line kept | `host_log.h`; `HOST_LOG_ECHO=1` prints lines to stderr |
| `esp_err.h` | the codes, `esp_err_to_name`; a failed `ESP_ERROR_CHECK` fails the test | |
| `esp_random.h` | xorshift32, the same sequence from the start of every test | `host_random_seed`, `host_random_push` |
| `esp_system.h` | `esp_restart`, `esp_reset_reason` (power-on), free heap sizes | `HOST_EXPECT_RESTART`, `host_restart_count`, `host_reset_reason_set` |
| `esp_timer.h` | on kernel timers; periods rounded up to ticks | through time |
| `esp_attr.h`, `esp_compiler.h` | placement attributes empty, `likely` and `unlikely` | |
| `assert.h`, `stdlib.h` | the C library's, with a failed `assert()` and `abort()` failing the test | `HOST_EXPECT_FAIL` |

Drivers, NVS, Wi-Fi, NimBLE, lwIP and the ROM are not in the base.

## Assertions

`host_test.h` brings Unity and everything in this table.

| Macro or call | Checks |
|---|---|
| `TEST_ASSERT_LOGGED(tag, text)` | a line with this tag (any when NULL) contains `text` |
| `TEST_ASSERT_NOT_LOGGED(tag, text)` | no such line |
| `TEST_ASSERT_LOG_COUNT(n, level)` | exactly `n` lines at `level` |
| `TEST_ASSERT_NO_LEAK(stmt)` | `stmt` leaves as many heap blocks and bytes in use |
| `HOST_EXPECT_FAIL(text, stmt)` | `stmt` makes the harness fail the test with a message containing `text` |
| `HOST_EXPECT_RESTART(stmt)` | `stmt` calls `esp_restart` |
| `host_fail(fmt, ...)` | fails the test; from a task, it prints the failure and ends the executable |

The assertions on a returned error are in `host_err.h`, for the suites that build the `errors` component. Each one
fails on `NULL` and frees the error it accepts.

| Macro | Checks |
|---|---|
| `TEST_ASSERT_ERR_IS(tag, e)` | the outer node has `tag` |
| `TEST_ASSERT_ERR_ONLY(tag, e)` | the outer node has `tag` and no cause |
| `TEST_ASSERT_ERR_ROOT(tag, e)` | the root cause has `tag` |
| `TEST_ASSERT_ERR_HAS(tag, e)` | a node of the chain has `tag` |

## Recorders

What the code under test sends away is kept, so a test asserts on it afterwards. A recorder is started in `setUp` and
stopped in `tearDown`. It counts everything, keeps the first items, and reading one that did not come fails the test.

| Header | Keeps | Read with |
|---|---|---|
| `host_reports.h`, for the suites that build `errors` | each error that ends in `err_report` or `err_report_ex`: a copy of its chain, its command, the task | `host_reports_count`, `host_reports_with(tag)`, `host_report(i)`, `HOST_REPORT_DATA(i, tag)` |
| `host_events.h`, for the suites that build `sys_event` | each event that passes the recorder's filters: key, payload, the task | `count`, `host_events_of(r, filter)`, `host_event(r, i)`, `SYS_EVENT_DATA` |

There is one error sink, so there is one recorder of reports. Event recorders are statics of the test file, as many as
it needs; `then` is called after each event, for a test that acts or looks at the moment it comes.

A sink or a listener of its own is for a suite that tests the sink or the event bus itself, or that reacts to what it
gets.

## Adding a stand-in

- Use ESP-IDF's header name, names, types and values; read the ESP-IDF source it stands for.
- Model what the firmware relies on, and fail the test (`host_fail`) on anything it does not model.
- Put its reset in `host_reset` if a test can change its state, and add its tests to `host_test/`.
- A fake of one driver or service belongs to the suite that needs it, not here.

## Layout and vendored code

```
tests/host/
  run.py          builds and runs the suites
  include/        ESP-IDF and FreeRTOS headers as the firmware sees them, and the harness API (host_*.h)
  src/            the harness: scheduler, ring buffer, heap, log, platform, test glue
  host_test/      the harness's own suite
  vendor/unity/            Unity 2.6 (MIT)
  vendor/fake-freertos/    fake-freertos (MIT) with the FreeRTOS V11.3.3 kernel headers (MIT)
```

Vendored code is kept unmodified and is built with its warnings off.
