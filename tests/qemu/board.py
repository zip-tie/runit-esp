"""The firmware in Espressif's QEMU, and a client of its console session (README.md). Standard library only."""

import binascii
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import tempfile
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
SYS, ACTIONS, LOG, SESSION, DEVICE, VM = 0x26, 0x28, 0x29, 0x2C, 0x2F, 0x34
HEAP = 0xE0  # components/qemu_board/qemu_heap.c

# The board QEMU makes: an ESP32-S3 with 8 MB of octal PSRAM.
TARGET = "esp32s3"
MACHINE = ["-M", TARGET, "-m", "8M", "-global", "driver=ssi_psram,property=is_octal,value=true"]
# What ESP-IDF prints on the console, past the log, when the firmware dies.
PANIC = re.compile(r"Guru Meditation|assert failed|abort\(\) was called|stack overflow|Stack canary|CORRUPT HEAP|"
                   r"Task watchdog got triggered")


class BoardError(Exception):
    """The board answered a command with an error, or did not answer."""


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


def flash_image(build):
    """The whole flash as the build would write it, the rest erased."""
    args = json.loads((build / "flasher_args.json").read_text())
    image = bytearray(b"\xff" * (int(args["flash_settings"]["flash_size"][:-2]) << 20))
    for offset, name in args["flash_files"].items():
        data = (build / name).read_bytes()
        image[int(offset, 0):int(offset, 0) + len(data)] = data
    return image


def efuse_image(build):
    """The chip's fuses (its revision and MAC), as `idf.py qemu` of the build's ESP-IDF sets them."""
    idf = json.loads((build / "project_description.json").read_text(encoding="utf-8"))["idf_path"]
    source = Path(idf, "tools/idf_py_actions/qemu_ext.py").read_text(encoding="utf-8")
    chip = source[source.index(f"'{TARGET}': QemuTarget("):]
    return binascii.unhexlify("".join(re.findall(r"'([0-9a-f]{40,})'", chip[:chip.index("strap_mode")])))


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

    def __init__(self, build, qemu):
        self._text, self.pushes, self.answers, self.hello = "", [], {}, None
        self._rest, self._seq, self.boot_id = b"", 0, None
        self._build = build
        self._dir = tempfile.TemporaryDirectory(prefix="runit_qemu_", ignore_cleanup_errors=True)
        flash, efuse = Path(self._dir.name, "flash.bin"), Path(self._dir.name, "efuse.bin")
        flash.write_bytes(flash_image(build))
        efuse.write_bytes(efuse_image(build))
        with socket.create_server(("127.0.0.1", 0)) as server:  # QEMU connects to it, so no byte of the boot is lost
            server.settimeout(20)
            self._qemu = subprocess.Popen(
                [qemu, "-nographic", "-monitor", "none", *MACHINE,
                 "-drive", f"file={flash},if=mtd,format=raw",
                 "-drive", f"file={efuse},if=none,format=raw,id=efuse",
                 "-global", f"driver=nvram.{TARGET}.efuse,property=drive,value=efuse",
                 "-serial", f"tcp:127.0.0.1:{server.getsockname()[1]}"],
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                self._line = server.accept()[0]
            except OSError as e:
                self.close()
                raise BoardError(f"QEMU did not start: {e}") from e

    def close(self):
        self._qemu.kill()
        self._qemu.wait()
        if hasattr(self, "_line"):
            self._line.close()
        self._dir.cleanup()

    # ---- The line: frames among the log's text (components/core/link_frame/link_frame.md) ------------------------

    @property
    def text(self):
        """What it printed outside of frames, with what no frame has followed yet."""
        return self._text + self._rest.decode("latin1")

    def _pump(self, seconds):
        self._line.settimeout(max(seconds, 0.001))
        try:
            data = self._line.recv(65536)
        except TimeoutError:
            return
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
        self._line.sendall(b"\0" + cobs_encode(frame + struct.pack("<H", crc16(frame))) + b"\0")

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
            self._pump(min(left, 0.2))
        return got

    def run(self, seconds):
        """Lets the board work for a while, taking what it sends."""
        end = time.monotonic() + seconds
        while (left := end - time.monotonic()) > 0:
            self._pump(left)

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

    def service(self, key, op, args=b"", dir=WRITE):
        return self.request(key, bytes([dir, op]) + args)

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
        """The least stack each task has had free since it started, in bytes, by the task's name."""
        rows = self.service(SYS, 9, dir=READ)
        return {name.split(b"\0")[0].decode(): free for name, free, _ in struct.iter_unpack("<16sHB", rows[1:])}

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
