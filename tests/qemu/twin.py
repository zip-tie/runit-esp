#!/usr/bin/env python3
"""Writes twin.json into a QEMU build: all that a program needs to start the simulated board, so it knows neither QEMU's
arguments nor the flash's layout (README.md "Starting the board from a program"). The build runs it, CMakeLists.txt.

    python tests/qemu/twin.py <build folder>
"""
import binascii
import json
import os
import re
import shutil
import sys
from pathlib import Path

# The board QEMU makes: a chip with 8 MB of octal PSRAM. {name}: what the program that starts it puts in.
ARGS = ["-nographic", "-monitor", "none", "-M", "{target}", "-m", "8M",
        "-global", "driver=ssi_psram,property=is_octal,value=true",
        "-drive", "file={flash},if=mtd,format=raw",
        "-drive", "file={efuse},if=none,format=raw,id=efuse",
        "-global", "driver=nvram.{target}.efuse,property=drive,value=efuse",
        "-serial", "tcp:127.0.0.1:{console}", "-serial", "tcp:127.0.0.1:{hardware}",
        "-semihosting-config", "enable=on,target=native"]  # what the simulated hardware tells, on QEMU's standard output


def find_qemu(given=None):
    """The emulator: `given`, $QEMU_XTENSA, ESP-IDF's tools folder (idf_tools.py install qemu-xtensa), then PATH."""
    given = given or os.environ.get("QEMU_XTENSA")
    if given:
        return given
    exe = "qemu-system-xtensa" + (".exe" if os.name == "nt" else "")
    roots = [os.environ.get("IDF_TOOLS_PATH"), "C:/Espressif/tools", Path.home() / ".espressif"]
    for root in filter(None, roots):
        found = sorted([*Path(root).glob(f"qemu-xtensa/*/qemu/bin/{exe}"),
                        *Path(root).glob(f"tools/qemu-xtensa/*/qemu/bin/{exe}")])
        if found:
            return str(found[-1])
    return shutil.which(exe)


def efuses(target, idf):
    """The chip's fuses (its revision and MAC), as `idf.py qemu` of the build's ESP-IDF sets them."""
    source = Path(idf, "tools/idf_py_actions/qemu_ext.py").read_text(encoding="utf-8")
    chip = source[source.index(f"'{target}': QemuTarget("):]
    return binascii.unhexlify("".join(re.findall(r"'([0-9a-f]{40,})'", chip[:chip.index("strap_mode")])))


def packages(target):
    """Where the images of packages are in the flash (components/core/package/store): the first slot, and a slot's bytes."""
    table = (Path(__file__).resolve().parents[2] / "config" / f"partitions_{target}.csv").read_text(encoding="utf-8")
    row = re.search(r"^packages,.*", table, re.M)[0].split(",")  # its name, type, subtype, offset, size
    return {"at": int(row[3], 16), "slot": 0x10000}


def write(build):
    about = json.loads((build / "project_description.json").read_text(encoding="utf-8"))
    flash = json.loads((build / "flasher_args.json").read_text())
    (build / "efuse.bin").write_bytes(efuses(about["target"], about["idf_path"]))
    (build / "twin.json").write_text(json.dumps({
        "qemu": find_qemu(),
        "args": [arg.replace("{target}", about["target"]) for arg in ARGS],
        "efuse": "efuse.bin",
        "flashSize": int(flash["flash_settings"]["flash_size"][:-2]) << 20,
        "flash": [{"at": int(at, 0), "file": name} for at, name in flash["flash_files"].items()],
        "packages": packages(about["target"]),
    }, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    write(Path(sys.argv[1]))
