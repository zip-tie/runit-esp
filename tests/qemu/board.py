"""The firmware in Espressif's QEMU, and a client of its console session (README.md). Standard library only."""

import atexit
import binascii
import json
import re
import select
import socket
import struct
import subprocess
import tempfile
import threading
import time
from pathlib import Path
from types import SimpleNamespace

ESP = Path(__file__).resolve().parents[2]  # runit-esp

# Frames (components/core/cmd/cmd.h) and the session's control ops (components/sys/sys_session/sys_session.h).
REQUEST, ANSWER, PUSH, CONTROL = range(4)
STATUS_ERROR = 1 << 2
READ, WRITE = 0, 1
CLIENT = 0xF0
SESSION_HELLO = 1
# The modules' numbers, which are their router keys (<module>_id.h).
SYS, ACTIONS, LOG, SESSION, DEVICE, VM, WIFI, STATS = 0x26, 0x28, 0x29, 0x2C, 0x2F, 0x34, 0x38, 0x3B
HEAP = 0xE0  # components/qemu_board/qemu_heap.c
SEND_MAX = 256  # bytes in one `send` line: the simulated hardware drops a longer one (sim_controls.c)
NUDGE = 0.2  # seconds with nothing sent on a line of the board, after which it gets something empty

# What ESP-IDF prints on the console, past the log, when the firmware dies.
PANIC = re.compile(r"Guru Meditation|assert failed|abort\(\) was called|stack overflow|Stack canary|CORRUPT HEAP|"
                   r"Task watchdog got triggered")


class BoardError(Exception):
    """The board answered a command with an error, or did not answer."""


def flash_image(build, twin, packages=None):
    """The whole flash as the build would write it, with these packages installed ({slot: image}), the rest erased."""
    image = bytearray(b"\xff" * twin["flashSize"])
    for part in twin["flash"]:
        data = (build / part["file"]).read_bytes()
        image[part["at"]:part["at"] + len(data)] = data
    for slot, data in (packages or {}).items():
        at = twin["packages"]["at"] + slot * twin["packages"]["slot"]
        image[at:at + len(data)] = data
    return image


def crc16(data):
    return binascii.crc_hqx(data, 0xFFFF)


def cobs_encode(data):
    out = bytearray()
    for block in data.split(b"\0"):
        while len(block) >= 254:
            out += b"\xff" + block[:254]
            block = block[254:]
        out += bytes([len(block) + 1]) + block
    return bytes(out)


def cobs_decode(code):
    """The bytes, or None when `code` is no COBS."""
    out, at = bytearray(), 0
    while at < len(code):
        n = code[at]
        if n == 0 or at + n > len(code):
            return None
        out += code[at + 1:at + n]
        at += n
        if n < 0xFF and at < len(code):
            out.append(0)
    return bytes(out)


class Board:
    """One emulated board, from its power on to close()."""

    def __init__(self, build, qemu, more_args=(), packages=None):
        self._text, self.pushes, self.answers, self.hello = "", [], {}, None
        self._rest, self._seq, self.boot_id, self._told = b"", 0, None, {}
        self.controls, self.sent, self.pictures, self._rows, self._sim_rest = {}, {}, {}, {}, b""
        self._build = build
        self._dir = tempfile.TemporaryDirectory(prefix="runit_qemu_", ignore_cleanup_errors=True)
        twin = json.loads((build / "twin.json").read_text(encoding="utf-8"))
        files = {"flash": Path(self._dir.name, "flash.bin"), "efuse": Path(self._dir.name, "efuse.bin")}
        files["flash"].write_bytes(flash_image(build, twin, packages))
        files["efuse"].write_bytes((build / twin["efuse"]).read_bytes())
        # QEMU connects to both lines, the console and the simulated hardware's, so no byte of the boot is lost.
        with (socket.create_server(("127.0.0.1", 0)) as server, socket.create_server(("127.0.0.1", 0)) as sim_server):
            server.settimeout(20)
            sim_server.settimeout(20)
            ports = {"console": server.getsockname()[1], "hardware": sim_server.getsockname()[1]}
            args = [arg.format(**files, **ports) for arg in twin["args"]]
            self._qemu = subprocess.Popen([qemu, *args, *more_args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                          stderr=subprocess.DEVNULL, bufsize=0)
            atexit.register(self._qemu.kill)  # a script that ends without close() leaves no emulator behind
            try:
                self._line = server.accept()[0]
                self._sim_line = sim_server.accept()[0]
                self._sim_out, told = socket.socketpair()
                threading.Thread(target=self._carry, args=(self._qemu.stdout, told), daemon=True).start()
            except OSError as e:
                self.close()
                raise BoardError(f"QEMU did not start: {e}") from e

    def close(self):
        self._qemu.kill()
        self._qemu.wait()
        for line in ("_line", "_sim_line", "_sim_out"):
            if hasattr(self, line):
                getattr(self, line).close()
        self._dir.cleanup()

    # ---- The line: frames among the log's text (components/core/link_frame/link_frame.md) ------------------------

    @property
    def text(self):
        """What it printed outside of frames, with what no frame has followed yet."""
        return self._text + self._rest.decode("latin1")

    def _pump(self, seconds):
        """Takes what the board sends within `seconds`. Everything that waits for the board does it here."""
        # QEMU's UARTs now and then keep the last bytes they took until one more comes, also while the board sends. These are
        # no frame and no control.
        for line, nothing in ((self._line, b"\0"), (self._sim_line, b"\n")):
            if time.monotonic() - self._told.get(line, 0) >= NUDGE:
                self._tell(line, nothing)
        ready = select.select([self._line, self._sim_out], [], [], max(seconds, 0))[0]
        if self._sim_out in ready:
            self._sim_pump()
        if self._line not in ready:
            return
        data = self._line.recv(65536)
        if not data:
            raise BoardError("QEMU ended; the board printed:\n" + self.printed())
        *chunks, self._rest = (self._rest + data).split(b"\0")
        for chunk in chunks:
            frame = cobs_decode(chunk) or b""
            if len(frame) >= 7 and crc16(frame[:-2]) == int.from_bytes(frame[-2:], "little"):
                self._take(frame[:-2])
            else:
                self._text += chunk.decode("latin1")

    def _take(self, frame):
        kind, src, key, seq = struct.unpack_from("<BBBH", frame)
        data = frame[5:]
        if kind >> 6 == ANSWER:
            self.answers[seq] = (bool(kind & STATUS_ERROR), data)
        elif kind >> 6 == PUSH:
            self.pushes.append(SimpleNamespace(key=key, src=src, data=data))
        elif kind >> 6 == CONTROL and data[:1] == bytes([SESSION_HELLO]):
            boot_id, build_id, peer_boot_id, is_open = struct.unpack_from("<IIIB", data, 1)
            self.hello = SimpleNamespace(boot_id=boot_id, build_id=build_id, peer=peer_boot_id, open=is_open)

    def _send(self, kind, key, seq, data):
        frame = struct.pack("<BBBH", kind << 6, CLIENT, key, seq) + data
        self._tell(self._line, b"\0" + cobs_encode(frame + struct.pack("<H", crc16(frame))) + b"\0")

    def _tell(self, line, data):
        line.sendall(data)
        self._told[line] = time.monotonic()

    def wait(self, what, ready, seconds):
        """Takes what comes until `ready()` is true, and returns that."""
        end = time.monotonic() + seconds
        while not (got := ready()):
            if self.panics():
                self.run(1)  # the rest of what it prints
                raise BoardError(f"{what}: the firmware died\n{self.printed()}")
            left = end - time.monotonic()
            if left <= 0:
                raise BoardError(f"{what}: nothing in {seconds} s; the board printed:\n{self.printed()}")
            self._pump(min(left, NUDGE))
        return got

    def run(self, seconds):
        """Lets the board work for a while, taking what it sends."""
        end = time.monotonic() + seconds
        while (left := end - time.monotonic()) > 0:
            self._pump(left)

    # ---- The simulated hardware's line (components/sim_hw/sim_controls.c) -----------------------------------------

    @staticmethod
    def _carry(out, told):
        """QEMU's output into a socket, which select() takes also on Windows."""
        with out, told:
            try:
                while data := out.read(65536):
                    told.sendall(data)
            except OSError:
                pass  # closed

    def _sim_pump(self):
        *lines, self._sim_rest = (self._sim_rest + self._sim_out.recv(65536)).split(b"\n")
        for told in (json.loads(line) for line in lines if line.startswith(b"{")):
            if "boot" in told:
                self.controls.clear()
                self.pictures.clear()
            elif told.get("gone"):
                self.controls.pop(told["id"], None)
            elif "tx" in told:
                self.sent[told["id"]] = self.sent.get(told["id"], b"") + bytes.fromhex(told["tx"])
            elif "row" in told:
                runs = struct.iter_unpack(">BH", bytes.fromhex(told["runs"]))
                self._rows.setdefault(told["id"], {})[told["row"]] = [c for count, c in runs for _ in range(count)]
            elif "shown" in told:
                self.pictures[told["id"]].update(self._rows.pop(told["id"], {}))
            else:
                self.controls.setdefault(told["id"], {}).update(told)
                if "width" in told:
                    self.pictures[told["id"]] = {}  # every row comes after its size

    def set(self, control, value):
        """What the user sets: a sensor's voltage, a pin's level (`control` is "<device>.<key>")."""
        self._tell(self._sim_line, f"set {control} {value}\n".encode())

    def send(self, control, data):
        """Bytes into a serial line of the board."""
        for at in range(0, len(data), SEND_MAX):
            self._tell(self._sim_line, f"send {control} {data[at:at + SEND_MAX].hex()}\n".encode())

    def shown(self, control, value, within=0, seconds=5):
        """Waits until the board shows `value` on a control, or a value `within` it."""
        def there():
            now = self.controls.get(control, {}).get("value")
            return now is not None and abs(now - value) <= within
        self.wait(f"{control} at {value}", there, seconds)

    # ---- The session (components/sys/sys_session/sys_session.md "Flow") ------------------------------------------

    def open(self, seconds=60):
        """Opens the session: hellos both ways until the board says that it is open at its side too."""
        mine = 0x51454D55
        self.hello = None
        end = time.monotonic() + seconds
        while not (self.hello and self.hello.open and self.hello.peer == mine):
            if time.monotonic() > end:
                raise BoardError(f"no session in {seconds} s; the board printed:\n{self.printed()}")
            seen = self.hello
            named = seen.boot_id if seen else 0
            self._send(CONTROL, SESSION, 0, struct.pack("<BIIIB", SESSION_HELLO, mine, 0, named, 0))
            answer_by = time.monotonic() + 1.0
            while self.hello is seen and time.monotonic() < answer_by:
                self._pump(0.1)
        self.boot_id = self.hello.boot_id

    def request(self, key, body, seconds=10):
        """One request and its answer's data."""
        self._seq = self._seq % 0xFFFF + 1
        seq = self._seq
        self.answers.pop(seq, None)
        self._send(REQUEST, key, seq, bytes(body))
        self.wait(f'answer of key 0x{key:02X} {bytes(body[:8]).hex(" ")}', lambda: seq in self.answers, seconds)
        error, data = self.answers.pop(seq)
        if error:
            raise BoardError(f'key 0x{key:02X} {bytes(body[:8]).hex(" ")}: error record {data.hex(" ")}')
        return data

    # ---- Commands ------------------------------------------------------------------------------------------------

    def service(self, key, op, args=b"", dir=WRITE, seconds=10):
        return self.request(key, bytes([dir, op]) + args, seconds)

    def device(self, device, op, args=b"", dir=WRITE):
        """A device command; `op` is (contract << 8) | number."""
        return self.request(DEVICE, struct.pack("<BBH", dir, device, op) + args)

    def create(self, device, type_id, config):
        self.device(device, DEVICE << 8, struct.pack("<HB", type_id, 0) + config)

    def remove(self, device):
        self.device(device, DEVICE << 8 | 4)

    def restart(self):
        """Restarts the board by its command and opens the session with the new boot."""
        old = self.boot_id
        self.service(SYS, 3)
        self.wait("the hello after a restart", lambda: self.hello.boot_id != old, 60)
        self.open()

    def tasks(self):
        """The least stack each task has had free since it started, in bytes, by the task's name. FreeRTOS cuts a name to
        15 characters, so two tasks may have one: the least of both."""
        rows = self.service(SYS, 9, dir=READ)
        least = {}
        for row, free, _ in struct.iter_unpack("<16sHB", rows[1:]):
            name = row.split(b"\0")[0].decode()
            least[name] = min(free, least.get(name, free))
        return least

    def counters(self):
        """What the board's modules have counted since the start, by the counter's code."""
        rows = self.service(STATS, 1, dir=READ)
        return dict(struct.iter_unpack("<II", rows[1:]))

    def heap(self):
        internal, psram, intact = struct.unpack("<IIB", self.request(HEAP, bytes([READ, 0])))
        return SimpleNamespace(internal=internal, psram=psram, intact=bool(intact))

    def boots(self):
        """How many times the chip started."""
        return len(re.findall(r"^rst:0x", self.text, re.MULTILINE))

    def printed(self):
        """What the board printed, for a failed test: its last lines, or its first panic with the calls it came from."""
        text = self.text
        died = PANIC.search(text)
        if not died:
            return text[-3000:]
        trace = re.search(r"Backtrace:((?: *0x\w+:0x\w+)+)", text[died.start():])
        calls = f"\nThe calls, the last one first:\n{self._calls(trace[1])}" if trace else ""
        return text[max(0, died.start() - 500):died.start() + 1500] + calls

    def _calls(self, trace):
        cache = (self._build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
        tool = re.search(r"^CMAKE_ADDR2LINE:FILEPATH=(.+)$", cache, re.MULTILINE)[1]
        addresses = re.findall(r"(0x\w+):0x", trace)
        elf = str(self._build / "runIT.elf")
        done = subprocess.run([tool, "-pfiaCe", elf, *addresses], capture_output=True, text=True)
        return done.stdout or done.stderr

    def panics(self):
        """The lines that only a dying firmware prints."""
        return [line.strip()[:200] for line in self.text.splitlines() if PANIC.search(line)]
