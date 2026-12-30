# runit-esp: rules for changing the firmware

The firmware of runIT on ESP-IDF v6.1 (ESP32-S3 and ESP32). These rules hold for every component. For what a module does, read its
`<module>.md` next to its code. Build and setup are in `CONTRIBUTING.md`.

## Language and docs

- Everything in the repository is English: code, comments, docs, descriptors and commit messages.
- A change to a module's logic updates its `<module>.md` in the same change. The doc covers logic, flow and constraints only:
  no API, no constants, no error codes. It describes the current state, with no history.
- Comments are Doxygen (`@file`, `@brief`, `@param`, `@return`, `/**< */` for fields). They match the code: a change that makes
  one stale fixes it.

## Layers

- The order is `core` → `sys` → `devices` / `providers` → `vm`, and `components/app/runit` composes them. A component depends on
  earlier layers only. Nothing depends on `app/runit`, and `main` only calls `runit_start()`.
- A lower module never names a module above it: there are no lists of modules, types, contracts or devices. Each one registers
  itself: `ROUTER_MODULE_REGISTER`, `SYS_DEVICE_TYPE_DEFINE`, `VM_BLOCK_TYPE_DEFINE`, `STATS_COUNTER_REGISTER`, `MODULE_ID_DECLARE` in its `<module>_id.h`,
  and its own data-matrix ports. Wiring between modules that cannot know each other goes in `app/runit/connectivity/`.
- ESP-IDF is named only behind a module's port or implementation folder (for example `esp/`, `lvgl_impl/`). The module's API
  and interface headers carry no ESP-IDF type.
- Drivers in `devices/chips/` and `devices/virtual/` (except `device_testdev`) depend only on contracts and `core/` wrappers
  (`board_time`, `board_mem`, `board_random`, `errors.h`), never on `freertos`, `utils`, `esp_*` or `Kconfig` (enforced by
  `device.cmake`).
- A driver is built in when it is popular, light or needs exact time. Any other device is a package, `packages/<name>/` (driver,
  descriptor, block, drawing, simulation, guide): it includes `runit_package.h` alone and holds to the same rules. How to write one is in
  `tools/package/guide.md`. A block for a device type's own commands is JSON only, `block_<id>.json` next to the driver.
- A component that self-registers keeps `WHOLE_ARCHIVE` in its `CMakeLists.txt`, because its error tags and table entries come
  from constructors and linker sets. A new `device_*` or `provider_*` goes into `PRIV_REQUIRES` of `app/runit`.

## Wire format and stored data

- These are wire format or stored data:
  - module numbers, op numbers and their sides;
  - packed frames and structs, with sizes pinned by `_Static_assert`;
  - event codes and flags;
  - enum values that the app reads;
  - error tags;
  - block type numbers, block state layouts and option bits;
  - record IDs and NVS keys;
  - the rows of a package interface (`PACKAGE_INTERFACE_DEFINE`): packages use them by number.

  Never renumber or re-layout them. A new one goes at the end, with the next number.
- The firmware, the app and the wire format change together, in one change, with no backward compatibility kept. The one
  exception is `SYS_ACTIONS_FIRMWARE_VERSION`: bump it by hand when a stored frame gets another meaning.
- Everything that comes from the wire is untrusted. Check IDs, counts and lengths before using them, and fail closed.

## Descriptors

- A contract, device, provider, VM block or error map has a JSON descriptor next to its code (`schemas/`). The descriptor follows
  the code in the same change: op numbers, argument structs, field offsets and the message of every error tag. `sync` compares
  the commands, the configs and the device types with the C code, and fails when they differ.
- After changing a descriptor, a schema, a `//#ref-*` enum or define group, a `#@limit` option or an error map, run
  `tools/descriptors/sync.sh` (or `sync.ps1`). Commit the updated `errors.json`, and leave `sync --check` green.
- A new error tag gets its message and hint in the module's `errors_<module>.json`. A tag that no code raises is removed from
  both the map and the JSON.

## Concurrency and runtime

- A lock guards state only. Never call out while holding it: no send, publish, `err_report`, listener or waiting driver call.
  Locks are not recursive, unless a module's doc says otherwise. Every wait has a timeout.
- Follow the lock order of `sys_device`: a device's lock, then the locks of the devices it uses, then the table's critical
  section.
- An error with no caller (on a task, a timer or an event loop) goes to `err_report`. What is lost where nothing can be
  reported (an ISR, a full queue) is counted in a `stats_counter_t`, registered with
  `STATS_COUNTER_REGISTER`, and its module's task reports the number.
- A walk along an error chain is bounded by `ERR_CHAIN_MAX`.
- Hot paths allocate nothing and never block: the VM pass, the block bodies, the data-matrix `in`, and the event and timer
  callbacks. Flash writes run on their own task.
- Timers are board timers (`board_timer_t`), never `esp_timer` or a FreeRTOS timer directly. A moment to wait for (a
  timeout, the next try) is a `board_deadline_t`. Time and delays come from `board_time`, capability-tagged heap from
  `board_mem`, RNG from `board_random`.
- Boot-to-shutdown RTOS objects are statically allocated via `U_*_DEFINE` (`utils.h`), never created dynamically at runtime.
  File-private zeroed state lives in `static struct { ... } s_<mod>;` with no initializer (`.bss`); large task-only tables off
  hot paths use `U_PSRAM_BSS` (never for ISRs, atomics, spinlocks, RTOS objects or initialized structs).
- Validate once at the boundary (public API, router, device ops, loader); internal `static` helpers trust validated input.
- A context that can go away is passed as an ID with a generation, never as a pointer to a driver's state or slot.
- Sizes and limits are Kconfig options (`Kconfig.runit`, `CONFIG_*`), never literals. A product that can overflow 32 bits (for
  example, power in mW) is computed in 64 bits.
- Code builds for 4-byte pointers (the board) and 8-byte ones: use `sizeof(void*)`, never a literal 4.
- Keep modules small: no state that only guards against a caller's mistake, no counter nobody reads, no second path to the same
  result.
- No leftovers or double defs: when replacing an API, macro or constant, remove the old one and update all callers. No
  compatibility aliases (`#define OLD NEW`) or commented-out dead code.

## Tests

- Unit tests (`host_test/`, `python tests/host/run.py`) are FIRST: never use `sleep`, `vTaskDelay` or threads; advance tasks
  and time with `host_idle()` and `host_ms()`. Logic changes come with tests in the same commit.

## Style and naming

- `snake_case` for functions/variables, `UPPER_SNAKE` for macros/constants. No leading `_` on public identifiers.
- Type suffixes: `_f` (function pointer/callback), `_t` (struct/typedef), `_h` (opaque handle), `_e` (enum).
- Use fixed-width integers (`uint8_t`, `int32_t`, …) and `bool` for data, not bare `int`/`long`/`short`.
- A value out of a fixed set, or a set of flags, is an enum with its size: `typedef enum sys_uart_mode_e : uint8_t { ... } sys_uart_mode_e;`. Fields,
  parameters and variables have that type, never `uint8_t` with the enum in a comment. The name starts with the module's, and the members
  share its prefix. A field that mixes in other values (an ID, bits of two kinds) stays an integer.
- Units in real notation at the end of identifiers: `_mV`, `_mA`, `_mW`, `_Hz`, `_us`, `_ms` (measured outputs signed).
- Commands are named for their value or action (`LEVEL`, `TIME`), never for a read/write side.
- C formatting is configured in `.clang-format` (2-space indent, `PointerAlignment: Left`, aligned macros/comments, `ColumnLimit: 0`
  and `ReflowComments: false` so `//#ref-*` / `//@alias` generator markers are never broken). Keep normal code lines within 120 columns.
- Match the surrounding code.
