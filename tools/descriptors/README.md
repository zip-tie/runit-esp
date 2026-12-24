# descriptors

The tools that check the JSON descriptors against `schemas/` and publish what the C code owns, as one bundle the app reads.

## Logic

- A descriptor is written by hand next to its code and found by its file name: `device_*.json`, `contract_*.json`, `provider_*.json`, `block_*.json` and `errors_<module>.json` in `components/`, `sim_*.json` in `tests/qemu/components/sim_hw/descriptors/`. A new one needs no registration.
- Each descriptor names its schema in `$schema`, a relative path to `schemas/`. The schemas' own `description` fields document the format.
- What lives in C is generated, never written twice:
  - **enums**: enums and `#define` groups marked `//#ref-enum`, `//#ref-defines` or `//#ref-streams`, plus every `MODULE_ID_DECLARE` and `STATS_COUNTER_REGISTER`. Only marked groups are published, and every member needs an `@alias`.
  - **limits**: Kconfig options marked `#@limit`, with the values from `config/runit.config`.
  - **errors**: the error maps of the modules, with the message templates and hints from their `errors_<module>.json`, and ESP-IDF's names for its codes.
  - **blocks**: a block's `wire_id` and `state_len` come from its C definition and go into the bundled copy only.
- `components/core/errors/errors.json` is kept in git. Everything else goes into the bundle.
- What a descriptor says of C is written by hand and compared with it: a command with its row in an op table and with the handlers registered for it, its arguments and a device's config with their C structs, a device's type with its driver's.
- Every text a user reads is English.

## Flow

1. `sync` runs, in order: enums, limits, errors, the bundle, schema validation, cross-checks.
2. The bundle (default `dist/descriptors/`, which git ignores) gets these folders: `devices/`, `contracts/` (scope device), `services/` (scope system), `providers/`, `blocks/`, `simulation/`, `common/` (enums, limits, errors and boards), `schemas/` and `bundle.json` (the format and firmware version). Files that no longer come from anything are removed.
3. Validation checks every descriptor and every bundle file against its schema. It also checks that each enum a descriptor names is published.
4. The cross-checks cover what no single schema can see: references between devices, contracts, providers and blocks, mirrored commands, controls, block numbers, and the groups of a simulated device. They also compare every command with the C code: symbol, number, module, sides, and the size, offset, name and type of its fields. An op in C without a command fails too, unless it is local to C.

```sh
tools/descriptors/sync.sh [--check] [--out DIR] [--boards DIR]     # Linux, macOS, Git Bash
tools/descriptors/sync.ps1 [--check] [--out DIR] [--boards DIR]    # Windows PowerShell, pwsh
```

- `--check` (CI): changes nothing in git and fails when `errors.json` is out of date.
- `--out DIR` or `RUNIT_BUNDLE_OUT`: put the bundle elsewhere.
- `--boards DIR`: also validate and bundle the `board*.json` files in that folder.

## Constraints

- Requires Python 3.8+ with `jsonschema` (`requirements.txt`). `tools/setup-hooks.*` of the runit-project workspace makes the repository's `.venv` with it. The runners and the git hooks use, in this order: `PYTHON`, the repository's `.venv`, the active virtualenv, then the first Python on the system that has `jsonschema`.
- The errors step needs ESP-IDF v6.1: `IDF_PATH`, or a firmware build in `build/` or `build_esp32/`.
- Values come from `config/sdkconfig.esp32s3` and `config/runit.config`.
- The comparison reads the C sources as text, without a compiler. A table row, a registered handler or a wire struct is written in the form the others have, or the step fails.
- Not compared: the codes and payloads of events, and the bytes and lists a handler builds by itself.
- Run `sync` after you change a descriptor, a schema, a marked enum, a `#@limit` option or an error map, and commit `errors.json` with the change. A commit should leave `sync --check` green.
- Never edit generated files by hand. The bundle refuses to write into a folder that is not empty and is not a bundle.
