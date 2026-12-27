"""A new firmware by commands (components/sys/sys_update): taken while the board runs, started by its restart, kept or
taken back."""

import json
import os
import re
import struct
import subprocess
import unittest
import zlib
from hashlib import sha256
from pathlib import Path

from board import READ, BoardError
from test_firmware import BoardTest, record_image, store, stored

UPDATE = 0x3D  # its commands' key (sys_update_id.h)
INFO, BEGIN, PART, END, ABORT, CONFIRM = 1, 2, 3, 4, 5, 6
IDLE, WRITING, READY, TAKEN_BACK = range(4)
CHUNK = 440
ELF_SHA = 24 + 8 + 144  # in the image: its header, its first segment's, then esp_app_desc_t up to app_elf_sha256


def firmware(build):
    """The image the build makes for the first slot."""
    parts = json.loads((build / "twin.json").read_text(encoding="utf-8"))["flash"]
    return (build / next(part["file"] for part in parts if part["at"] == 0x10000)).read_bytes()


def changed(image, *changes):
    """The image with bytes changed, `(at, bytes)`, and its checksum and SHA-256 right again."""
    image = bytearray(image[:-32])  # the SHA-256 of all before it
    for at, data in changes:
        for i, byte in enumerate(data):
            image[-1] ^= image[at + i] ^ byte  # the checksum: every byte of the segments, by XOR
            image[at + i] = byte
    return bytes(image + sha256(image).digest())


def place_of(build, image, symbol):
    """Where in the image a function's code is."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    tool = re.search(r"^CMAKE_NM:FILEPATH=(.+)$", cache, re.MULTILINE)[1]
    names = subprocess.run([tool, str(build / "runIT.elf")], capture_output=True, text=True, check=True).stdout
    address = int(re.search(rf"^(\w+) \w {symbol}$", names, re.MULTILINE)[1], 16)
    at = 24
    for _ in range(image[1]):
        start, size = struct.unpack_from("<II", image, at)
        if start <= address < start + size:
            return at + 8 + address - start
        at += 8 + size
    raise ValueError(symbol)


class UpdateTest(BoardTest):
    def setUp(self):
        super().setUp()
        self.build = Path(os.environ["RUNIT_QEMU_BUILD"])
        self.old = firmware(self.build)
        self.new = changed(self.old, (ELF_SHA, b"\x11\x22\x33\x44"))

    def info(self):
        names = ("state", "confirmed", "room", "taken", "build")
        return dict(zip(names, struct.unpack("<BBIII", self.board.service(UPDATE, INFO, dir=READ))))

    def send(self, image, whole=None):
        packed = zlib.compress(image, 9)
        self.board.service(UPDATE, BEGIN, struct.pack("<II", len(whole or image), len(packed)))
        for at in range(0, len(packed), CHUNK):
            self.board.service(UPDATE, PART, struct.pack("<I", at) + packed[at:at + CHUNK])

    def install(self, image):
        self.send(image)
        self.board.service(UPDATE, END, seconds=30)


class Update(UpdateTest):
    def test_a_damaged_firmware_is_refused_and_nothing_changes(self):
        before = self.info()
        damaged = bytearray(self.new)
        damaged[100_000] ^= 1

        self.send(bytes(damaged))
        with self.assertRaisesRegex(BoardError, "error record"):
            self.board.service(UPDATE, END, seconds=30)

        self.assertEqual(before, self.info() | {"taken": 0})
        self.assertEqual((IDLE, 1), (before["state"], before["confirmed"]))

    def test_what_is_no_packed_firmware_ends_the_update(self):
        self.board.service(UPDATE, BEGIN, struct.pack("<II", 1000, 1000))

        with self.assertRaisesRegex(BoardError, "error record"):
            self.board.service(UPDATE, PART, struct.pack("<I", 0) + b"\xff" * 100)

        self.assertEqual(IDLE, self.info()["state"])

    def test_an_update_gives_its_memory_back(self):
        self.board.service(UPDATE, BEGIN, struct.pack("<II", 1000, 1000))
        self.board.service(UPDATE, ABORT)
        self.board.run(0.5)
        before = self.board.heap()

        for _ in range(10):
            self.board.service(UPDATE, BEGIN, struct.pack("<II", 1000, 1000))
            self.board.service(UPDATE, ABORT)

        self.board.run(0.5)
        after = self.board.heap()
        self.assertEqual((before.internal, before.psram, True), (after.internal, after.psram, after.intact))


class UpdateKept(UpdateTest):
    boots = 3

    def test_a_new_firmware_runs_and_stays_once_it_is_confirmed(self):
        record = record_image(bytes([0x26, READ, 1]))
        store(self.board, 100, record)
        self.install(self.new)
        self.assertEqual(READY, self.info()["state"])

        self.board.restart()

        self.assertEqual((0x44332211, 0), (self.info()["build"], self.info()["confirmed"]))
        with self.assertRaisesRegex(BoardError, "error record"):
            self.board.service(UPDATE, BEGIN, struct.pack("<II", 1000, 1000))  # the other slot is the way back
        self.board.service(UPDATE, CONFIRM)
        self.board.restart()
        self.assertEqual((0x44332211, 1, IDLE), tuple(self.info()[k] for k in ("build", "confirmed", "state")))
        self.assertEqual(record, stored(self.board, 100))


class UpdateTakenBack(UpdateTest):
    boots = 3

    def test_a_restart_before_it_is_confirmed_brings_the_old_one_back(self):
        old = self.info()["build"]
        self.install(self.new)
        self.board.restart()

        self.board.restart()

        self.assertEqual((old, 1, TAKEN_BACK), tuple(self.info()[k] for k in ("build", "confirmed", "state")))


class UpdateThatDies(UpdateTest):
    def tearDown(self):
        """The new firmware's panic is what the test is about."""

    def test_a_firmware_that_crashes_at_its_start_is_taken_back(self):
        old = self.info()["build"]
        at = place_of(self.build, self.new, "runit_start")
        self.install(changed(self.new, (at, b"\0" * 6)))  # ill: a panic
        boot = self.board.boot_id

        self.board.service(0x26, 3)
        self.board.panics = list
        self.board.wait("the old firmware", lambda: self.board.boots() == 3 and self.board.hello.boot_id != boot, 60)
        self.board.open()

        self.assertIn("Guru Meditation", self.board.text)
        self.assertEqual((old, 1, TAKEN_BACK), tuple(self.info()[k] for k in ("build", "confirmed", "state")))


if __name__ == "__main__":
    unittest.main()
