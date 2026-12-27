#!/usr/bin/env python3
"""Builds the firmware for Espressif's QEMU and runs its tests there (tests/qemu/README.md).

    python tests/qemu/run.py                  # build for the ESP32-S3, then every test
    python tests/qemu/run.py -k stack         # only the tests whose name contains "stack"
    python tests/qemu/run.py --no-build       # what is built already
    python tests/qemu/run.py --packages       # only the tests of packages, with firmwares of their own

Needs ESP-IDF v6.1 (found by tools/idf.sh and tools/idf.ps1), its QEMU and Python 3.10 or later. Exit code 0 when every
test passed.
"""
import argparse
import os
import subprocess
import sys
import unittest

from board import ESP
from twin import find_qemu

TARGET = "esp32s3"


# What the tests of packages run: a firmware without the driver that comes in a package, and one with other addresses.
PACKAGED = ("device_ina3221", "device_ina3221 device_ads7128")


def folder_of(without):
    """Where tools/idf builds the image without those components."""
    return f"build_qemu_{TARGET}" + (f"_without_{without.replace('device_', '').replace(' ', '_')}" if without else "")


def build(without=""):
    """Builds the image, without the components `without`; the build's own output shows only when it fails."""
    if os.name == "nt":
        cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ESP / "tools/idf.ps1"),
               "-Target", TARGET, "-Qemu", *(["-Without", without] if without else []), "build"]
    else:
        cmd = [str(ESP / "tools/idf.sh"), "-t", TARGET, "-q", *(["-w", without] if without else []), "build"]
    print(f"building {folder_of(without)} (the first time takes minutes) ...", flush=True)
    done = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if done.returncode:
        sys.exit(done.stdout[-6000:] + f"\nthe build failed: exit code {done.returncode}")


def build_package():
    """The INA3221 and the LM75 as packages, with a kit of the boards' firmware (tools/package/README.md)."""
    if not (ESP / "dist/package-kit/kit.json").is_file():
        sys.exit("no kit: build the firmware for both chips, then python tools/package/package.py kit")
    for folder in ("components/devices/chips/device_ina3221", "tools/package/template/device"):
        subprocess.run([sys.executable, str(ESP / "tools/package/package.py"), "build", str(ESP / folder), "--out",
                        str(ESP / "dist/library")], check=True)


def main():
    parser = argparse.ArgumentParser(description="The firmware's tests in QEMU (tests/qemu/README.md).")
    parser.add_argument("-k", metavar="TEXT", action="append", help="only tests whose name contains TEXT")
    parser.add_argument("--no-build", action="store_true", help="run what is built already")
    parser.add_argument("--packages", action="store_true", help="the tests of packages, with firmwares of their own")
    parser.add_argument("--qemu", help="qemu-system-xtensa, when it is not in ESP-IDF's tools or on PATH")
    args = parser.parse_args()

    qemu = find_qemu(args.qemu)
    if not qemu:
        sys.exit("QEMU not found: python $IDF_PATH/tools/idf_tools.py install qemu-xtensa, or give --qemu")
    tests = ["test_firmware", "test_update", "test_devices", "test_boards"]
    firmware = folder_of("")
    if args.packages:
        tests, (firmware, other) = ["test_packages"], [folder_of(without) for without in PACKAGED]
        if not args.no_build:
            for without in PACKAGED:
                build(without)
        build_package()
        os.environ |= {"RUNIT_PACKAGE": str(ESP / "dist/library/runit-ina3221-1.0.0.runitpkg"),
                       "RUNIT_QEMU_OTHER": str(ESP / other)}
    elif not args.no_build:
        build()
    os.environ |= {"RUNIT_QEMU": str(qemu), "RUNIT_QEMU_BUILD": str(ESP / firmware)}
    unittest.main(module=None, argv=["run.py", "-v", *(f"-k{k}" for k in args.k or []), *tests])


if __name__ == "__main__":
    main()
