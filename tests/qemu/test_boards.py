"""Two boards linked over a UART in QEMU (README.md), a client on each: run.py runs these. Each test has boards of its
own. What one board's client does with the other board must not wait for what the other's client does with this one."""

import os
import struct
import time
import unittest
from pathlib import Path

from board import DEVICE, LOG, READ, REQUEST, SESSION, SYS, VM, WRITE, Board, BoardError
from test_firmware import (I2C_SCAN, IO_LEVEL, IO_MODE, IO_MODE_OUTPUT, IO_TOGGLE, NO_PIN, PWM, RECORD, STACK_MARGIN, TEST,
                           make_devices, passes, record_image, remove_devices, start_program, store, stored)

LINK = 21  # the link's UART device: its line is the simulated hardware's "21.line"
UART, FRAMED = 0x004D, 0
UART_CONFIG = struct.pack("<BBIBB", 1, FRAMED, 115200, 0, 1) + bytes([0, 17, 0, 18]) + NO_PIN * 2
PROVIDER, PROVIDER_LIST, FIRST_UART_PROVIDER = 0x2B, 0x2B02, 0x0C
GPIO, ALIAS, HERE = 0x0040, 22, 0
CREATE_REMOTE = 0x2F07
PIN = 5
PEERS, ATTACH, FORWARD = 2, 3, 5
CALL_TIMEOUT = 1.0  # CONFIG_ROUTER_CALL_TIMEOUT_MS
PING = bytes([SYS, READ, 1])  # the board's uptime


def forward(board, request):
    """SESSION FORWARD's body: `request` for the board with the id `board`."""
    return bytes([WRITE, FORWARD, board]) + request


class Pair:
    """Two boards, ids 1 and 2, with a session between them; what one sends on its UART the other gets."""

    def __init__(self, build, qemu):
        self.boards, self._at = [], [0, 0]
        try:
            for _ in range(2):
                self.boards.append(Board(build, qemu))
            for i, board in enumerate(self.boards):
                board.open()
                board.service(SESSION, 1, struct.pack("<B16s", i + 1, f"board {i + 1}".encode()))
                board.run(0.5)
                board.open()  # under its new id
                board.create(LINK, UART, UART_CONFIG)
                board.wait("the link's provider", lambda b=board: self._provider(b), 5)
                board.service(SESSION, ATTACH, struct.pack("<BBH", self._provider(board), 0, 0))
            self.until(lambda: all(self._linked(b) for b in self.boards), 20)
        except BaseException:
            self.close()
            raise

    def close(self):
        for board in self.boards:
            board.close()

    @staticmethod
    def _provider(board):
        rows = board.request(PROVIDER, struct.pack("<BBH", READ, 0xFF, PROVIDER_LIST))
        return next((row[0] for row in struct.iter_unpack("<BBB", rows[1:]) if row[0] >= FIRST_UART_PROVIDER), None)

    def _linked(self, board):
        self.run(0.2)
        rows = board.service(SESSION, PEERS, dir=READ)
        return any(peer in (1, 2) and is_open for _, is_open, peer in
                   (struct.unpack_from("<BBB", rows, at) for at in range(1, len(rows), 20)))

    def step(self, seconds=0.002):
        """Takes what both boards send and carries the link's bytes over."""
        for i, board in enumerate(self.boards):
            board._pump(seconds)
            sent = board.sent.get(f"{LINK}.line", b"")
            if len(sent) > self._at[i]:
                self.boards[1 - i].send(f"{LINK}.line", sent[self._at[i]:])
                self._at[i] = len(sent)

    def run(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.step()

    def until(self, ready, seconds):
        end = time.monotonic() + seconds
        while not ready():
            if time.monotonic() > end:
                raise TimeoutError("\n".join(b.printed() for b in self.boards))
            self.step()

    def ask(self, *asked, seconds=10):
        """Requests (board 1 or 2, key, body) sent together: a list of (ok, data), in the same order."""
        waiting, got = {}, {}
        for n, (which, key, body) in enumerate(asked):
            board = self.boards[which - 1]
            board._seq = board._seq % 0xFFFF + 1
            board._send(REQUEST, key, board._seq, bytes(body))
            waiting[n] = (board, board._seq)

        def answered():
            for n, (board, seq) in waiting.items():
                if n not in got and seq in board.answers:
                    error, data = board.answers.pop(seq)
                    got[n] = (not error, data)
            return len(got) == len(waiting)
        self.until(answered, seconds)
        return [got[n] for n in range(len(asked))]

    def timeouts(self):
        return sum(b.text.count("ERR_ROUTER_CALL_TIMEOUT") for b in self.boards)


class Behind(Board):
    """Board 2 as board 1's client uses it: every command goes through board 1."""

    def __init__(self, pair):
        self._pair = pair

    def request(self, key, body, seconds=10):
        (ok, data), = self._pair.ask((1, SESSION, forward(2, bytes([key]) + bytes(body))), seconds=seconds)
        if not ok:
            raise BoardError(f"error record {data.hex(' ')}")
        return data


class TwoBoards(unittest.TestCase):
    def setUp(self):
        self.pair = Pair(Path(os.environ["RUNIT_QEMU_BUILD"]), os.environ["RUNIT_QEMU"])
        self.addCleanup(self.pair.close)

    def tearDown(self):
        self.pair.run(0.2)
        for board in self.pair.boards:
            self.assertEqual([], board.panics(), board.printed())
            self.assertEqual(1, board.boots(), f"the chip started again:\n{board.printed()}")

    def test_forwards_both_ways_at_once_are_all_answered(self):
        rounds = [self.pair.ask((1, SESSION, forward(2, PING)), (2, SESSION, forward(1, PING))) for _ in range(20)]

        self.assertEqual([[True, True]] * 20, [[ok for ok, _ in answers] for answers in rounds])
        self.assertEqual(0, self.pair.timeouts())

    def test_a_burst_of_forwards_from_both_sides_is_all_answered(self):
        both = [(1, SESSION, forward(2, PING)), (2, SESSION, forward(1, PING))]

        answers = self.pair.ask(*both * 10, seconds=20)

        self.assertEqual([True] * 20, [ok for ok, _ in answers])
        self.assertEqual(0, self.pair.timeouts())

    def test_devices_of_each_other_read_and_written_both_ways_at_once_are_all_answered(self):
        for which, board in enumerate(self.pair.boards, 1):
            board.device(HERE, IO_MODE, bytes([PIN, IO_MODE_OUTPUT]))
            alias = struct.pack("<HBBB", GPIO, 3 - which, HERE, 1)
            self.assertTrue(self.pair.ask((which, DEVICE, struct.pack("<BBH", WRITE, ALIAS, CREATE_REMOTE) + alias))[0][0])

        for level in [1, 0] * 8:
            write = struct.pack("<BBH", WRITE, ALIAS, IO_LEVEL) + bytes([PIN, level])
            read = struct.pack("<BBH", READ, ALIAS, IO_LEVEL) + bytes([PIN])
            answers = self.pair.ask(*[(which, DEVICE, body) for body in (write, read) for which in (1, 2)])

            self.assertEqual([True] * 4, [ok for ok, _ in answers])
            self.assertEqual([bytes([PIN, level])] * 2, [data for _, data in answers[2:]])
        self.assertEqual(0, self.pair.timeouts())

    def test_the_task_of_a_boards_commands_keeps_its_stack_margin_under_load(self):
        far, image = Behind(self.pair), record_image(bytes([SYS, READ, 1]) * 40)
        far.service(LOG, 1, bytes([3, 1, 1]))
        make_devices(far)
        far.device(TEST, IO_MODE, bytes([0, IO_MODE_OUTPUT]))
        start_program(far)
        for _ in range(10):
            far.device(TEST, IO_TOGGLE, b"\0")
            far.device(TEST, I2C_SCAN, dir=READ)
            with self.assertRaises(BoardError):
                far.device(PWM, IO_LEVEL, bytes([200, 1]))
        store(far, RECORD, image)
        self.assertEqual(image, stored(far, RECORD))
        self.assertGreater(passes(far), 5)
        far.service(VM, 1)
        remove_devices(far)

        free = {name: free for name, free in self.pair.boards[1].tasks().items() if name.startswith("router_")}
        print("\n" + "\n".join(f"    {least:6} {name}" for name, least in free.items()))
        self.assertIn("router_peer_tas", free)
        self.assertEqual({}, {name: least for name, least in free.items() if least < STACK_MARGIN})

    def test_a_forward_to_a_third_board_is_refused_at_once(self):
        there_and_back = forward(2, bytes([SESSION]) + forward(1, PING))

        start = time.monotonic()
        (ok, _), = self.pair.ask((1, SESSION, there_and_back))

        self.assertFalse(ok)
        self.assertLess(time.monotonic() - start, CALL_TIMEOUT)
        self.assertEqual(0, self.pair.timeouts())
