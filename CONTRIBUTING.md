# Contributing to runit-esp

## Build

- Linux / macOS: `tools/idf.sh` (`-t esp32s3|esp32`, `-p <port>` to flash and monitor)
- Windows: `tools/idf.ps1` (same options)
- VS Code: the tasks in `.vscode/tasks.json`

ESP-IDF v6.1 is required. Configuration is in `config/`.

- The runIT components have their own options tree (`Kconfig.runit`, values in `config/runit.config`), separate from ESP-IDF's sdkconfig. Each component gets its own header, so a change rebuilds only the code that uses that component.
- Each target has its own build folder and its own sdkconfig. Both sdkconfigs and `runit.config` are in git, so everyone builds the same configuration, and switching targets rebuilds nothing.
- When a Kconfig default changes, the build picks up the new value at once. A value that someone set by hand stays.
- Project records and the board's JSON have a flash partition of their own, so they do not wear out the small NVS records.

## Packages

Devices that are not built in are in `packages/`. After a firmware build for the ESP32-S3, the ESP32 and the simulated board
(`tools/idf.sh -q`, `tools/idf.ps1 -Qemu`), `python tools/package/package.py kit` and then `python tools/package/package.py
library` build them into `dist/library`, which runit-app brings with it (`npm run sync`). See `tools/package/README.md`.

## Module docs

Every module has a `<module>.md` next to its code, for example `components/sys/wireless/sys_wifi/sys_wifi.md`. It describes the module's logic, flow and constraints: concepts only. It contains no API, no constants and no error codes.

- Update the doc in the same change whenever you change the module's logic. Changes to internal state only do not need it.
- Keep it short and simple.

## Descriptors

The JSON descriptors (devices, contracts, providers, VM blocks, error texts, simulated hardware) live next to their code. Their schemas are in `schemas/`. After you change one, or a marked enum, a `#@limit` option or an error map, run `tools/descriptors/sync.sh` (or `sync.ps1`, or the VS Code task "runIT: sync descriptors") and commit the updated `errors.json`. See `tools/descriptors/README.md`.

## Tests

A module's tests run on a PC, against the board's real configuration: `python tests/host/run.py`. They need gcc and
Python 3 only; what to install on Windows and Linux is in `tests/host/README.md` ("Requirements"). They live in the
module's `host_test/` folder. Read `tests/README.md` before writing one; the harness is described in
`tests/host/README.md`. A change to a module's logic comes with tests that fail without it.

The real ESP32-S3 image runs in Espressif's QEMU, with no board: `python tests/qemu/run.py`. It checks the tasks' stacks,
a restart and built-in drivers on simulated hardware. Run it after a change to a task, a stack size, the start sequence or
a built-in driver, and with `--with-update` after a change to the firmware update; what it cannot check (radio, wires, time), the simulated hardware
and how to install QEMU is in `tests/qemu/README.md`.
