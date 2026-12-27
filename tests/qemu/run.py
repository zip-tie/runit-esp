#!/usr/bin/env python3
"""Builds the firmware for Espressif's QEMU and runs its tests there (tests/qemu/README.md).

    python tests/qemu/run.py                  # build for the ESP32-S3, then the tests
    python tests/qemu/run.py --with-update    # the firmware update's too: minutes more
    python tests/qemu/run.py -k stack         # only the tests whose name contains "stack"
    python tests/qemu/run.py --no-build       # what is built already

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


FOLDER = f"build_qemu_{TARGET}"  # where tools/idf builds it


def build():
    """Builds the image; the build's own output shows only when it fails."""
    if os.name == "nt":
        cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ESP / "tools/idf.ps1"),
               "-Target", TARGET, "-Qemu", "build"]
    else:
        cmd = [str(ESP / "tools/idf.sh"), "-t", TARGET, "-q", "build"]
    print(f"building {FOLDER} (the first time takes minutes) ...", flush=True)
    done = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if done.returncode:
        sys.exit(done.stdout[-6000:] + f"\nthe build failed: exit code {done.returncode}")


def main():
    parser = argparse.ArgumentParser(description="The firmware's tests in QEMU (tests/qemu/README.md).")
    parser.add_argument("-k", metavar="TEXT", action="append", help="only tests whose name contains TEXT")
    parser.add_argument("--no-build", action="store_true", help="run what is built already")
    parser.add_argument("--with-update", action="store_true",
                        help="also the firmware update's tests (test_update.py): they send whole images, minutes more")
    parser.add_argument("--qemu", help="qemu-system-xtensa, when it is not in ESP-IDF's tools or on PATH")
    args = parser.parse_args()

    qemu = find_qemu(args.qemu)
    if not qemu:
        sys.exit("QEMU not found: python $IDF_PATH/tools/idf_tools.py install qemu-xtensa, or give --qemu")
    tests = ["test_firmware", "test_devices", *(["test_update"] if args.with_update else [])]
    if not args.no_build:
        build()
    os.environ |= {"RUNIT_QEMU": str(qemu), "RUNIT_QEMU_BUILD": str(ESP / FOLDER)}
    unittest.main(module=None, argv=["run.py", "-v", *(f"-k{k}" for k in args.k or []), *tests])


if __name__ == "__main__":
    main()
