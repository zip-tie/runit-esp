"""What the firmware must do in QEMU (README.md): run.py builds it and runs these. Each test has a board of its own."""

import binascii
import os
import struct
import unittest
from pathlib import Path

from board import ACTIONS, LOG, READ, SYS, VM, WIFI, WRITE, Board, BoardError

# Every task keeps this much of its stack unused in every test. An interrupt of the real board that QEMU does not
# raise (the radio's, a bus's) saves its context on the task's stack too.
STACK_MARGIN = 512
# ESP-IDF's own small tasks, which run only its code: 1280 bytes for ipc0 and ipc1.
IDF_STACK_MARGIN = {"ipc0": 256, "ipc1": 256}

# Devices with no hardware behind them: the test device has every contract and a simulated I2C bus with chips on it.
TESTDEV, PCA9685 = 0x004E, 0x0041
TEST, PWM = 10, 11  # the IDs the tests give them
RECORD = 100  # an action of the user's: the first ones are the board's own, written again at every boot
WIFI_SCAN = 5
NO_PIN = b"\xff\xff"
TESTDEV_CONFIG = struct.pack("<BBBI", 16, 4, 1, 115200)
PCA9685_CONFIG = struct.pack("<BB", TEST, 0x40) + NO_PIN
IO_LEVEL, IO_TOGGLE, IO_PWM_DUTY, IO_MODE = 0x0100, 0x0101, 0x0102, 0x0104
I2C_SCAN = 0x0204
IO_MODE_OUTPUT = 3


def record_image(*frames):
    """A stored record: its commands back to back, each with its length (sys_actions.md)."""
    return b"".join(struct.pack("<H", len(f)) + f for f in frames)


def store(board, record, image):
    board.service(ACTIONS, 3, struct.pack("<IH", record, len(image)))
    for at in range(0, len(image), 256):
        board.service(ACTIONS, 4, struct.pack("<H", at) + image[at:at + 256])
    board.service(ACTIONS, 5, struct.pack("<I", binascii.crc32(image)))


def stored(board, record):
    size = struct.unpack_from("<H", board.service(ACTIONS, 8, struct.pack("<I", record), READ))[0]
    image = b""
    while len(image) < size:
        image += board.service(ACTIONS, 7, struct.pack("<IH", record, len(image)), READ)
    return image


def start_program(board):
    """A program on every pass: counts (kept in flash), a sine of the count, and that as a duty of the PWM chip."""
    f32, mutable, retentive, none = 5, 1, 1 << 4, 0xFFFF
    name = b"count"
    objects = [struct.pack("<HHBB", 0, 4, f32 | len(name) << 4, mutable | retentive) + name,
               struct.pack("<HHBB", 1, 4, f32, mutable)]
    values = [struct.pack("<HHHf", i, 0, 4, 0.0) for i in (0, 1)]
    paths = [struct.pack("<HHBB", i, i, 0, 0) for i in (0, 1)]
    op_in, op_k, op_add, op_mul, op_abs, op_sin = 1, 2, 6, 8, 18, 27

    def expression(constant, code):
        return struct.pack("<BBHf", 1, 0, len(code), constant) + bytes(code)

    def block(index, kind, inputs, outputs, state):
        head = struct.pack("<HHBBBBBBHH", index, index, kind, len(inputs), len(outputs), 0, 0, 0, len(state), none)
        return head + struct.pack(f"<{len(inputs) + len(outputs)}H", *inputs, *outputs) + state

    fields = 6  # VM_DEV_FIELDS_MAX: the state of a device block has the constants, the idle ones and the last sent
    duty = struct.pack(f"<HHHBB{3 * fields}i", PWM, IO_PWM_DUTY, 0, 0, WRITE, 3, *[0] * (3 * fields - 1))
    blocks = [block(0, 1, [0], [0], expression(1.0, [op_in, 0, op_k, 0, op_add])),
              block(1, 1, [0], [1], expression(4000.0, [op_in, 0, op_sin, op_abs, op_k, 0, op_mul])),
              block(2, 32, [none, 1], [], duty)]
    board.service(VM, 2, struct.pack("<HHHI", len(objects), len(paths), len(blocks), 8192))
    for op, records in ((3, objects), (4, values), (5, paths)):
        board.service(VM, op, bytes([len(records)]) + b"".join(records))
    for b in blocks:
        board.service(VM, 6, b)
    board.service(VM, 7, struct.pack("<BHH", 2, 0, 1))  # its values as telemetry
    board.service(VM, 8, bytes([5]))


def passes(board):
    return struct.unpack_from("<I", board.service(VM, 10, dir=READ), 8)[0]


def errors_reported(board):
    return board.service(LOG, 2, b"\0", READ)[0]


def make_devices(board):
    board.create(TEST, TESTDEV, TESTDEV_CONFIG)
    board.create(PWM, PCA9685, PCA9685_CONFIG)


def remove_devices(board):
    board.remove(PWM)
    board.remove(TEST)


class BoardTest(unittest.TestCase):
    """Every test: a board that has just started, no panic or start of the chip that the test did not ask for, and at its
    end every task with a margin of its stack."""

    boots = 1
    qemu_args = ()
    packages = {}  # what is installed from the start: {slot: a package's image}

    def setUp(self):
        self.board = Board(Path(os.environ["RUNIT_QEMU_BUILD"]), os.environ["RUNIT_QEMU"], self.qemu_args, self.packages)
        self.addCleanup(self.board.close)
        self.board.open()

    def tearDown(self):
        self.board.run(0.2)
        self.assertEqual([], self.board.panics(), self.board.printed())
        self.assertEqual(self.boots, self.board.boots(), f"the chip started again:\n{self.board.printed()}")
        tasks = self.board.tasks()
        self.assertGreater(len(tasks), 10)
        low = {name: free for name, free in tasks.items() if free < IDF_STACK_MARGIN.get(name, STACK_MARGIN)}
        self.assertEqual({}, low)


class Firmware(BoardTest):
    def test_boot_reports_no_error(self):
        self.board.run(2)

        self.assertEqual(0, errors_reported(self.board), self.board.printed())

    def test_a_refused_command_answers_its_error_and_the_board_goes_on(self):
        with self.assertRaises(BoardError):
            self.board.device(99, IO_LEVEL, b"\0", READ)

        self.assertGreater(struct.unpack("<I", self.board.service(SYS, 1, dir=READ))[0], 0)

    def test_wifi_is_refused_at_once_and_the_board_goes_on(self):
        with self.assertRaisesRegex(BoardError, "error record"):
            self.board.request(WIFI, bytes([WRITE, WIFI_SCAN]), seconds=2)

        self.assertGreater(struct.unpack("<I", self.board.service(SYS, 1, dir=READ))[0], 0)

    def test_the_modules_counters_are_read_together_and_nothing_was_lost(self):
        counters = self.board.counters()

        # sys_event's two, sys_device_remote's, vm_core's: gathered by the linker from their own sources
        self.assertLessEqual({0x2E0001, 0x2E0002, 0x310001, 0x340001}, set(counters))
        self.assertEqual({0}, set(counters.values()))

    def test_a_chip_driver_works_on_the_simulated_bus(self):
        make_devices(self.board)

        found = self.board.device(TEST, I2C_SCAN, dir=READ)

        self.assertEqual([0x20, 0x40, 0x48, 0x50], [a for a in range(128) if found[a // 8] >> a % 8 & 1])
        self.board.device(PWM, IO_PWM_DUTY, struct.pack("<BI", 0, 2048))

    def test_a_program_drives_a_chip_with_no_error(self):
        make_devices(self.board)

        start_program(self.board)
        self.board.run(1)

        self.assertGreater(passes(self.board), 20)
        self.assertEqual(0, errors_reported(self.board), self.board.printed())
        self.assertTrue([p for p in self.board.pushes if p.key == VM], "no telemetry")

    def test_the_stacks_are_enough_under_load(self):
        self.board.service(LOG, 1, bytes([3, 1, 1]))  # every log line, on the console too, and the errors' traces
        make_devices(self.board)
        self.board.device(TEST, IO_MODE, bytes([0, IO_MODE_OUTPUT]))
        start_program(self.board)

        for i in range(40):
            self.board.device(TEST, IO_TOGGLE, b"\0")
            self.board.device(TEST, I2C_SCAN, dir=READ)
            with self.assertRaises(BoardError):
                self.board.device(PWM, IO_LEVEL, bytes([200, 1]))  # a chain of errors, reported and logged
            if i % 10 == 0:
                store(self.board, RECORD, record_image(bytes([SYS, READ, 1]) * 40 + bytes([i])))
        self.assertGreater(passes(self.board), 20)
        self.board.service(VM, 1)
        remove_devices(self.board)

        tasks = self.board.tasks()
        print("\n" + "\n".join(f"    {free:6} {name}" for name, free in sorted(tasks.items(), key=lambda t: t[1])))

    def test_devices_and_programs_give_their_memory_back(self):
        def round_trip():
            make_devices(self.board)
            start_program(self.board)
            self.board.run(0.2)
            self.board.service(VM, 1)
            remove_devices(self.board)
            self.board.run(0.2)

        round_trip()  # what is made once and kept
        before = self.board.heap()
        for _ in range(5):
            round_trip()
        after = self.board.heap()

        self.assertTrue(after.intact)
        self.assertEqual((before.internal, before.psram), (after.internal, after.psram))


class FirmwareRestart(BoardTest):
    boots = 2

    def test_a_stored_record_survives_a_restart(self):
        image = record_image(bytes([SYS, READ, 1]), bytes(range(1, 200)))
        store(self.board, RECORD, image)

        self.board.restart()

        self.assertEqual(image, stored(self.board, RECORD))
