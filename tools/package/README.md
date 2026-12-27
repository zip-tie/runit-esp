# Packages

A package is a device type outside the firmware: the same driver as under `components/devices/`, with the same descriptor,
built into one file, `author-name-1.0.0.runitpkg`, for every chip. Block types come next, on the same base.
`components/core/package/package.md` says how it works.

A board installs an image of a package by the commands of the module Packages (`contract_package.json`). The app has no screen
for it yet.

## Commands

You need Python 3.8 or later with `jsonschema` and Espressif's `xtensa-esp-elf` compiler, which ESP-IDF v6.1 installs. When it
is not found, give its folder in `RUNIT_TOOLCHAIN`.

```sh
python package.py new device anna/bme280   # a folder with a driver that builds
python package.py build bme280             # makes bme280/anna-bme280-1.0.0.runitpkg
python package.py show bme280/anna-bme280-1.0.0.runitpkg
python package.py library drivers --out library
```

`library` builds every package it finds in the folders and writes `library.json`: names, versions, sizes, what each one holds
and which interfaces it needs. It refuses two packages with one name or one number.

## The folder

`new` starts one as an LM75 temperature sensor under your name: settings, a value to read, a timer, an event.

| File | What it is |
|---|---|
| `runit-package.json` | The name `author/name`, the version, the license |
| `*.c`, `*.h` | The driver, or several |
| `device_<id>.json` | The descriptor of each device type |
| `part_<id>.json` | Optional: the drawing for the canvas |
| `README.md` | Optional: how to wire it and what to set. Pictures (`.svg`, `.png`) may stand beside it |

All of them go into the package, the sources too.

The number of a device type comes from its author and its id, so two authors do not take one by chance. `new` writes it and
`build` checks it. The author `runit` is for what is in `runit-esp`: those keep the numbers they have in the firmware.

## The driver

It is written as any driver of the firmware (`sys_device_driver.h`) and includes the same headers. A driver under
`components/devices/chips/` or `virtual/` becomes a package when a `runit-package.json` stands next to it, with no change in
its source.

What it may use is what the interfaces open: the headers named in `package_core.h` and `sys_device_package.h`. The build says
what is not there and what to do instead:

- **Static variables.** A package has no memory of its own, and two devices of one type would share them. Keep everything in
  the device's struct. `const` tables are fine.
- **FreeRTOS, ESP-IDF, registers of the chip.** A driver reaches the hardware through the contracts.
- **Error codes of its own.** Raise those of the contracts and of `errors.h`.
- **Exact timing in microseconds** (1-Wire, DHT, HC-SR04). No contract has it yet.

A device's ops and its timer's steps run under its lock, so its fields need no atomics. Only what an interrupt or a `NOLOCK` op
shares with them does.

## Numbers that stay

- **The author and the id** of a device type give its number, which projects store.
- **The create struct** is stored in projects too. Changing it is a new major version.

## The kit

The other commands work with a kit: the headers the interfaces open, their helpers compiled for each chip, the list of what
the firmware gives. `package.py kit` makes it in `dist/package-kit` from the firmware built for both chips (`tools/idf`). It can be
copied anywhere: this tool and the template are in it, and nothing of the firmware's sources or of ESP-IDF.

It stops when the headers an interface opens have changed. When packages built before still work, run it with `--accept`; when
they do not, raise the interface's version first.

## A new kind

A kind is a linker set of the firmware with a descriptor. It needs an interface in the firmware (`package.h`, "An interface"),
and a class in `_kinds.py`: how to read its entries from an image and what has to agree with the descriptor.
