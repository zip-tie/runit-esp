"""A device's driver that is not in the firmware but in a package (components/core/package): written into the flash of a
running board, it works as the built-in one on the same simulated hardware. run.py --packages builds what these need: a
firmware without the INA3221, a second one whose addresses are others, and the package."""

import json
import os
import struct
import unittest
import zipfile
from pathlib import Path
from unittest import mock

import board as emulator
from board import READ, Board, BoardError
from test_devices import (BUS, CHIP, INA3221, INT, INT_2, MONITOR_ALERT, MONITOR_CURRENT, MONITOR_VOLTAGE, DeviceTest,
                          pin)
from test_firmware import record_image, store

PACKAGE = 0x3C  # its commands' key (package_router.h)
LIST, BEGIN, PART, END, REMOVE = 1, 2, 3, 4, 5
EMPTY, WRITING, LOADED, REFUSED = range(4)
SLOT, CHUNK = 2, 256
INA_CONFIG = struct.pack("<B2s2sBH", 0x40, pin(INT), pin(INT_2), 0, 10)
LM75, LM75_TEMPERATURE = 0x4445, 0xFF00
FILE = os.environ.get("RUNIT_PACKAGE")
OTHER = os.environ.get("RUNIT_QEMU_OTHER")  # the build with other addresses


@unittest.skipUnless(FILE, "run.py --packages")
class Packages(DeviceTest):
    """The INA3221 from a package."""

    # A change of the MMU's table by one core ends QEMU now and then when the other one runs in a thread of its own.
    qemu_args = ("-accel", "tcg,thread=single")

    def setUp(self):
        super().setUp()
        with zipfile.ZipFile(FILE) as pack:
            self.image = pack.read("bin/esp32s3.bin")

    def install(self, image=None, slot=SLOT):
        image = image or self.image
        self.board.service(PACKAGE, BEGIN, bytes([slot]))
        for at in range(0, len(image), CHUNK):
            self.board.service(PACKAGE, PART, struct.pack("<BI", slot, at) + image[at:at + CHUNK])
        self.board.service(PACKAGE, END, bytes([slot]))

    def uninstall(self, slot=SLOT):
        self.board.service(PACKAGE, REMOVE, bytes([slot]))

    def state(self, slot=SLOT):
        """(state, size, CRC) of a slot."""
        rows = self.board.service(PACKAGE, LIST, bytes([slot]), dir=READ)
        self.assertEqual(16, rows[0])
        return struct.unpack_from("<BII", rows, 2)

    def make_ina(self):
        self.make_chip(INA3221, INA_CONFIG)

    def remove_ina(self):
        self.board.remove(CHIP)
        self.board.remove(BUS)

    def measures(self, millivolts):
        self.board.set("21.voltage_1", millivolts)
        self.settles(millivolts, lambda: self.read(MONITOR_VOLTAGE, b"\0"), 8)

    def test_the_firmware_does_not_know_the_type_before_it_is_installed(self):
        with self.assertRaisesRegex(BoardError, "error record"):
            self.make_ina()

        self.assertEqual((EMPTY, 0, 0), self.state())

    def test_an_installed_driver_measures_and_warns(self):
        self.install()
        self.assertEqual((LOADED, len(self.image), int.from_bytes(self.image[60:64], "little")), self.state())
        self.make_ina()

        self.measures(10000)
        self.board.set("21.current_1", 1500)
        self.settles(1500, lambda: self.read(MONITOR_CURRENT, b"\0"), 5)
        self.board.device(CHIP, MONITOR_ALERT, struct.pack("<BBi", 0, 0, 2000))
        self.board.run(0.3)
        self.board.set("21.current_1", 2500)

        self.assertAlmostEqual(2500, self.event(0x06, 4), delta=10)

    def test_a_package_in_use_stays_and_an_unused_one_goes(self):
        self.install()
        self.make_ina()

        with self.assertRaisesRegex(BoardError, "error record"):
            self.uninstall()
        self.measures(5000)
        self.remove_ina()
        self.uninstall()

        self.assertEqual((EMPTY, 0, 0), self.state())
        with self.assertRaisesRegex(BoardError, "error record"):
            self.make_ina()

    def test_damaged_and_foreign_images_are_refused(self):
        with zipfile.ZipFile(FILE) as pack:
            foreign = pack.read("bin/esp32.bin")
        damaged = bytearray(self.image)
        damaged[200] ^= 1
        for name, image in (("damaged", bytes(damaged)), ("for another chip", foreign), ("cut", self.image[:-256])):
            with self.subTest(name), self.assertRaisesRegex(BoardError, "error record"):
                self.install(image)
            self.assertEqual(REFUSED, self.state()[0])

        self.install()  # the slot is not lost

        self.assertEqual(LOADED, self.state()[0])

    def test_one_type_is_not_installed_twice(self):
        self.install()

        with self.assertRaisesRegex(BoardError, "error record"):
            self.install(slot=SLOT + 1)

        self.assertEqual((LOADED, REFUSED), (self.state()[0], self.state(SLOT + 1)[0]))

    def test_devices_and_packages_that_come_and_go_leave_no_memory(self):
        self.install()
        self.make_ina()
        self.remove_ina()
        self.uninstall()
        self.board.run(0.5)
        before = self.board.heap()

        for _ in range(8):
            self.install()
            for _ in range(5):
                self.make_ina()
                self.measures(3300)
                self.remove_ina()
            self.uninstall()

        self.board.run(0.5)
        after = self.board.heap()
        self.assertTrue(after.intact)
        self.assertEqual((before.internal, before.psram), (after.internal, after.psram))

    def test_it_works_while_the_flash_is_written(self):
        self.install()
        self.make_ina()
        self.board.device(CHIP, MONITOR_ALERT, struct.pack("<BBi", 0, 0, 2000))

        frame = struct.pack("<BBBH", 0x2F, READ, CHIP, MONITOR_VOLTAGE) + b"\0"

        for turn in range(10):
            store(self.board, 100 + turn, record_image(*[frame] * 100))
            if turn == 5:
                self.install(slot=SLOT + 1, image=self.other_type())
            self.measures(1000 * (turn + 1))

        self.assertEqual(LOADED, self.state()[0])

    def test_a_package_brings_its_chip_to_the_simulated_board(self):
        self.install(self.other_type("simulated"), slot=SLOT + 1)
        self.install(self.other_type())
        rows = [self.board.service(PACKAGE, LIST, bytes([slot]), dir=READ)[1:50] for slot in (SLOT, SLOT + 1)]
        self.assertEqual([(LOADED, "example/lm75", (1, 0, 0), role) for role in (0, 1)],
                         [(row[1], row[10:42].split(b"\0")[0].decode(), struct.unpack("<3H", row[42:48]), row[48]) for row in rows])

        self.make_chip(LM75, struct.pack("<BhH", 0x48, 30, 100))
        for degrees in (21, -12, 29):
            self.board.set("21.temperature", degrees * 1000)
            self.settles(degrees * 1000, lambda: self.read(LM75_TEMPERATURE), 500)
        self.board.set("21.temperature", 31000)
        self.assertEqual(31000, self.event(0x8000 | LM75, 1))

        with self.assertRaisesRegex(BoardError, "error record"):
            self.uninstall(SLOT + 1)  # a chip of it is on the bus
        self.remove_ina()
        self.uninstall(SLOT + 1)
        self.uninstall()

    def other_type(self, chip="esp32s3"):
        """The LM75 of the library: another type, beside the INA3221."""
        with zipfile.ZipFile(Path(FILE).with_name("example-lm75-1.0.0.runitpkg")) as pack:
            return pack.read(f"bin/{chip}.bin")


@unittest.skipUnless(FILE, "run.py --packages")
class PackagesAfterAStart(Packages):
    """What is installed is there after a start."""

    boots = 2

    # The tests of Packages have run on their own.
    locals().update({name: None for name in dir(Packages) if name.startswith("test_")})

    def test_it_is_there_after_a_restart(self):
        self.install()
        self.board.restart()
        self.board.run(1)

        self.assertEqual(LOADED, self.state()[0])
        self.make_ina()
        self.measures(7000)


@unittest.skipUnless(FILE and OTHER, "run.py --packages")
class PackagesAndANewFirmware(Packages):
    """The board gets another firmware, over USB, and keeps its packages."""

    locals().update({name: None for name in dir(Packages) if name.startswith("test_")})

    def test_a_package_gets_the_addresses_of_the_new_firmware(self):
        self.install()
        flash = bytearray(Path(self.board._dir.name, "flash.bin").read_bytes())
        at = 0x690000 + SLOT * 0x10000 + 0x8000
        old = bytes(flash[at:at + 0x1000])
        self.board.close()
        build = Path(OTHER)
        for part in json.loads((build / "twin.json").read_text(encoding="utf-8"))["flash"]:
            data = (build / part["file"]).read_bytes()
            flash[part["at"]:part["at"] + len(data)] = data

        with mock.patch.object(emulator, "flash_image", lambda *_: flash):
            self.board = Board(build, os.environ["RUNIT_QEMU"], self.qemu_args)
        self.addCleanup(self.board.close)
        self.board.open()
        self.board.run(1)

        self.assertEqual(LOADED, self.state()[0])
        new = Path(self.board._dir.name, "flash.bin").read_bytes()[at:at + 0x1000]
        self.assertNotEqual(old, new, "the second firmware has the addresses of the first one: this proves nothing")
        self.make_ina()
        self.measures(9000)
