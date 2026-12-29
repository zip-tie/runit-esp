#!/usr/bin/env python3
"""Packages: device types, and later block types, that are not in the firmware (README.md).

  python package.py new device AUTHOR/NAME [--dir DIR]   a folder to start from: a working temperature sensor
  python package.py build FOLDER [--out DIR]             builds FOLDER into AUTHOR-NAME-VERSION.runitpkg
  python package.py library [FOLDER ...] [--out DIR]     builds every package in the folders (runit-esp: packages/)
                                                         and lists them in library.json
  python package.py show FILE                            what is in a package
  python package.py kit [--build DIR ...] [--accept] [--out DIR]
                                                         in runit-esp: the kit the others need, from the built firmware

Needs Python 3.8+ with jsonschema and Espressif's xtensa-esp-elf compiler (--toolchain DIR or RUNIT_TOOLCHAIN when it is
not found by itself).
"""
import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import _build  # noqa: E402
import _kit  # noqa: E402
from _image import ImageError  # noqa: E402
from _kinds import Device  # noqa: E402

ESP = HERE.parents[1]  # runit-esp, when this is not a copy in a kit
KIT = HERE if (HERE / "kit.json").is_file() else ESP / "dist" / "package-kit"
TEMPLATES = {"device": (Device, "example", "lm75")}


def new(args):
    if not re.fullmatch(r"[a-z][a-z0-9-]*/[a-z][a-z0-9_]*", args.name):
        raise ImageError(f"{args.name}: a name is author/name, in lower case (anna/bme280)")
    author, name = args.name.split("/")
    folder = Path(args.dir or name).resolve()
    if folder.exists() and any(folder.iterdir()):
        raise ImageError(f"{folder} is not empty")
    kind, old_author, old_name = TEMPLATES[args.kind]
    old, now = kind.number(old_author, old_name), kind.number(author, name)
    swaps = [(f"{old_author}/{old_name}", args.name), (f"0x{old:04X}", f"0x{now:04X}"), (str(old), str(now)),
             (old_name.upper(), name.upper()), (old_name, name)]
    # A name on its own or in an identifier, not a longer one: LM75B is the chip the registers are of.
    swaps = [(re.compile(rf"(?<![A-Za-z0-9]){re.escape(a)}(?![A-Za-z0-9])"), b) for a, b in swaps]
    folder.mkdir(parents=True, exist_ok=True)
    for path in sorted((HERE / "template" / args.kind).iterdir()):
        text = path.read_text(encoding="utf-8")
        for a, b in swaps:
            text = a.sub(b, text)
        (folder / path.name.replace(old_name, name)).write_text(text, encoding="utf-8", newline="\n")
    print(f"{folder}: the driver of an LM75 temperature sensor under your name, to change into yours. "
          f"Its type ID is 0x{now:04X}")


def build(args):
    path, record, warnings = _build.build(args.folder, _kit.Kit(args.kit, args.toolchain), args.out or args.folder)
    for warning in warnings:
        print(warning, file=sys.stderr)
    print(path)
    for chip, image in record["images"].items():
        print(f"  {chip:17} {image['size']} B: code {image['code']}, constants {image['const']}, "
              f"{image['fixes']} addresses")


def library(args):
    folders = args.folders or [ESP / "packages"]
    out = args.out or KIT.parent / "library"
    rows, problems = _build.library(folders, _kit.Kit(args.kit, args.toolchain), out)
    for row in rows:
        print(f"{row['name']:24} {row['version']:8} " + ", ".join(f"{c} {size} B" for c, size in row["images"].items()))
    print(f"{out}: {len(rows)} packages")
    if problems:
        raise ImageError("\n".join(problems))


def show(args):
    manifest, record, names = _build.read_package(args.file)
    print(f"{manifest['name']} {manifest['version']}, {manifest['license']}")
    for entry in record["holds"]:
        print(f"  {entry['kind']} {entry['id']}, number 0x{entry['number']:04X}: {entry['alias']}")
    print("  needs " + ", ".join(f"module 0x{use['module']:02X} version {use['version']}" for use in record["uses"]))
    print("  " + ", ".join(names))


def kit(args):
    if not (ESP / "components").is_dir():
        raise ImageError("a kit is made in runit-esp")
    builds = args.build or [ESP / "build", ESP / "build_esp32", ESP / "build_qemu_esp32s3", ESP / "build_qemu_esp32"]
    print(_kit.make(ESP, builds, args.out or KIT, args.accept))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    def command(name, run, *, uses_kit=False):
        made = sub.add_parser(name)
        made.set_defaults(run=run)
        if uses_kit:
            made.add_argument("--out", type=Path)
            made.add_argument("--kit", type=Path, default=KIT)
            made.add_argument("--toolchain")
        return made

    made = command("new", new)
    made.add_argument("kind", choices=sorted(TEMPLATES))
    made.add_argument("name")
    made.add_argument("--dir")
    command("build", build, uses_kit=True).add_argument("folder", type=Path)
    command("library", library, uses_kit=True).add_argument("folders", type=Path, nargs="*")
    command("show", show).add_argument("file", type=Path)
    made = command("kit", kit)
    made.add_argument("--build", type=Path, action="append")
    made.add_argument("--accept", action="store_true")
    made.add_argument("--out", type=Path)
    args = parser.parse_args()
    try:
        args.run(args)
    except ImageError as error:
        sys.exit(f"ERROR: {error}")


if __name__ == "__main__":
    main()
