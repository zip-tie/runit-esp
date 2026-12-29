# Packages

A package adds a device type to a board and to the app without a new firmware: a driver, its descriptor, its block, its drawing,
its simulation and its guide in one file, `author-name-1.0.0.runitpkg`. `components/core/package/package.md` says how a board runs it.

**How to write one is in `API.md`** of the kit: a guide, a whole package, and every function and field there is, for a person and for
a language model. It is made by `package.py kit` from [guide.md](guide.md), the template and the headers, so it cannot fall behind them.

## Commands

You need Python 3.8 or later with `jsonschema` and Espressif's `xtensa-esp-elf` compiler, which ESP-IDF v6.1 installs. When it
is not found, give its folder in `RUNIT_TOOLCHAIN`.

```sh
python package.py new device anna/bme280   # a folder with a driver that builds
python package.py build bme280             # makes bme280/anna-bme280-1.0.0.runitpkg
python package.py show bme280/anna-bme280-1.0.0.runitpkg
python package.py library drivers --out library
```

With no folder, `library` builds those of `runit-esp/packages` into `dist/library`, which runit-app brings with it
(`npm run sync`).

`library` builds every package it finds in the folders and writes `library.json`: names, versions, sizes, what each one holds
and which interfaces it needs. It refuses two packages with one name or one number.

The author `runit` is for what is in `runit-esp`: its device types keep the numbers they have in the firmware.

## What is in the file

A zip: the folder as it is, `bin/<chip>.bin` for each chip, `bin/simulated-<chip>.bin` too when there is a model, and `build.json`, what the
build found out (sizes, checksums, what it holds, which interfaces it uses).

## The kit

The other commands work with a kit: the headers the interfaces open, their helpers compiled for each chip, the list of what
the firmware gives, and how big an image a board takes (`build` stops at a bigger one). `package.py kit` makes it in
`dist/package-kit` from the firmware built for both chips and for the simulated board of each (`tools/idf`, `-Qemu`). It can be
copied anywhere: this tool and the template are in it, and nothing of the firmware's sources or of ESP-IDF.

It stops when the headers an interface opens have changed. When packages built before still work, run it with `--accept`; when
they do not, raise the interface's version first.

## A new kind

A kind is a linker set of the firmware with a descriptor. It needs an interface in the firmware (`package.h`, "An interface"),
and a class in `_kinds.py`: how to read its entries from an image and what has to agree with the descriptor.
