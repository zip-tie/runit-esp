"""From a linked package to its image (components/core/package/package.h), without a chip.

The package is linked at two places. A word that differs between the two holds an address, and how much it differs says
of what: the code, the constants, or something of the firmware. So nothing is guessed from the linker's own tables, and
a word of another kind stops the build. A third link checks the result: the image put at a third place has to be, byte
for byte, what the linker makes for that place (_build.py).
"""
import struct
import zlib
from collections import namedtuple

HEADER = struct.Struct("<IBBBBIII32s3HBBI")
USE = struct.Struct("<BBHII")
MAGIC, FORMAT = 0x474B5052, 1
CHIPS = {"esp32": 1, "esp32s3": 2}
CODE, CONST, ROW = range(3)
DRIVER, SIMULATION = range(2)  # package_role_e
NAME_MAX = 31
CRC_AT = HEADER.size - 4
WORDS_MAX, ROWS_MAX, USES_MAX = 1 << 18, 1 << 9, 8
ROW_SPAN = 0x1000  # what one row takes of the stand-in addresses of a link, so an offset from it is told from the next

Fix = namedtuple("Fix", "word kind use row")
Use = namedtuple("Use", "module version rows entries entries_size")
Image = namedtuple("Image", "chip options uses code consts fixes name version role")


class ImageError(Exception):
    """What is wrong with a package, in words for its author."""


class Elf:
    """The sections and symbols of a little-endian ELF32 file."""

    def __init__(self, data):
        if data[:6] != b"\x7fELF\x01\x01":
            raise ImageError("not a 32-bit little-endian ELF file")
        table, = struct.unpack_from("<I", data, 32)
        count, names = struct.unpack_from("<HH", data, 48)
        rows = [struct.unpack_from("<10I", data, table + 40 * i) for i in range(count)]

        def text(at):
            return data[at:data.index(b"\0", at)].decode()

        self.sections = []  # (name, type, flags, address, bytes)
        for name, kind, flags, addr, at, size, *_ in rows:
            body = bytes(size) if kind == 8 else data[at:at + size]
            self.sections.append((text(rows[names][4] + name), kind, flags, addr, body))
        self.symbols = []  # (name, value, size, section name or None)
        for kind, link, at, size in ((r[1], r[6], r[4], r[5]) for r in rows):
            if kind != 2:
                continue
            for pos in range(at, at + size, 16):
                name, value, length, _, _, index = struct.unpack_from("<IIIBBH", data, pos)
                where = self.sections[index][0] if 0 < index < count else None
                self.symbols.append((text(rows[link][4] + name), value, length, where))

    def body(self, name):
        return next((s[4] for s in self.sections if s[0] == name), b"")

    def value(self, symbol):
        return next(value for name, value, _, _ in self.symbols if name == symbol)

    def loaded(self):
        """The names of the sections that take memory."""
        return [name for name, _, flags, _, body in self.sections if flags & 2 and body]

    def executable(self):
        return [name for name, _, flags, _, body in self.sections if flags & 4 and body]


def padded(body):
    return body + bytes(-len(body) % 4)


def row_stand_in(rows_at, interface, row):
    """The address that stands for a row in a link."""
    return rows_at + ROW_SPAN * (interface * ROWS_MAX + row)


def derive(first, second, first_at, second_at):
    """(code, constants, fixes) of one package linked at first_at and at second_at, each (code, constants, rows). `use`
    of a fix is the interface's place in the kit."""
    code, consts = padded(first.body(".code")), padded(first.body(".const"))
    a, b = code + consts, padded(second.body(".code")) + padded(second.body(".const"))
    if len(a) != len(b) or len(code) != len(padded(second.body(".code"))):
        raise ImageError("the package links to another size at another address")
    if len(a) // 4 > WORDS_MAX:
        raise ImageError(f"{len(a)} bytes of code and constants, at most {WORDS_MAX * 4}")
    moved = {second_at[kind] - first_at[kind]: kind for kind in (CODE, CONST, ROW)}
    out, fixes = bytearray(a), []
    for word, ((x,), (y,)) in enumerate(zip(struct.iter_unpack("<I", a), struct.iter_unpack("<I", b))):
        if x == y:
            continue
        kind = moved.get(y - x)
        if kind is None:
            raise ImageError(f"byte {word * 4} holds an address that is not on its own in a word "
                             "(a pointer in a packed struct, or a part of one)")
        offset, use, row = x - first_at[kind], 0, 0
        if kind == ROW:
            slot, offset = divmod(offset, ROW_SPAN)
            use, row = divmod(slot, ROWS_MAX)
        struct.pack_into("<I", out, word * 4, offset & 0xFFFFFFFF)
        fixes.append(Fix(word, kind, use, row))
    return bytes(out[:len(code)]), bytes(out[len(code):]), fixes


def pack(image):
    """The bytes of an Image."""
    if len(image.uses) > USES_MAX:
        raise ImageError(f"works with {len(image.uses)} modules, at most {USES_MAX}")
    words = [f.word | f.kind << 18 | f.use << 20 | f.row << 23 for f in image.fixes]
    body = b"".join(USE.pack(*use) for use in image.uses) + image.code + image.consts + struct.pack(f"<{len(words)}I", *words)
    out = bytearray(HEADER.pack(MAGIC, FORMAT, CHIPS[image.chip], len(image.uses), image.options, len(image.code),
                                len(image.consts), len(words), image.name.encode(), *image.version, image.role, 0, 0) + body)
    struct.pack_into("<I", out, CRC_AT, zlib.crc32(out))
    return bytes(out)


def unpack(data):
    """The Image in `data`, checked as a board does it."""
    if len(data) < HEADER.size:
        raise ImageError("shorter than an image's header")
    (magic, layout, chip, use_count, options, code_size, const_size, fix_count, name, *version, role, _,
     crc) = HEADER.unpack_from(data)
    if magic != MAGIC or layout != FORMAT:
        raise ImageError("not a package's image of this format")
    code_at = HEADER.size + USE.size * use_count
    const_at = code_at + code_size
    fixes_at = const_at + const_size
    if code_size % 4 or const_size % 4 or len(data) != fixes_at + 4 * fix_count:
        raise ImageError("the sizes in the header are not the image's")
    blank = bytearray(data)
    struct.pack_into("<I", blank, CRC_AT, 0)
    if zlib.crc32(blank) != crc:
        raise ImageError("damaged: its CRC is another one")
    names = {number: name for name, number in CHIPS.items()}
    if chip not in names or use_count > USES_MAX:
        raise ImageError("its header has a chip or a number of modules that there is not")
    uses = [Use(*USE.unpack_from(data, HEADER.size + USE.size * i)) for i in range(use_count)]
    if any(use.entries % 4 or use.entries + use.entries_size > const_size for use in uses):
        raise ImageError("its entries are outside the constants")
    fixes = []
    for fix, in struct.iter_unpack("<I", data[fixes_at:]):
        fix = Fix(fix & 0x3FFFF, fix >> 18 & 3, fix >> 20 & 7, fix >> 23)
        if fix.word * 4 >= code_size + const_size or fix.kind > ROW or \
                (fix.kind == ROW and (fix.use >= use_count or fix.row >= uses[fix.use].rows)):
            raise ImageError("a fix points outside the image")
        fixes.append(fix)
    return Image(names[chip], options, uses, data[code_at:const_at], data[const_at:fixes_at], fixes,
                 name.split(b"\0")[0].decode("ascii", "replace"), tuple(version), role)


def place(image, code_at, const_at, row_address):
    """What a board does on installing: the code and the constants for these addresses. row_address(module, row)."""
    out = bytearray(image.code + image.consts)
    for fix in image.fixes:
        value, = struct.unpack_from("<I", out, fix.word * 4)
        base = row_address(image.uses[fix.use].module, fix.row) if fix.kind == ROW else (code_at, const_at)[fix.kind]
        struct.pack_into("<I", out, fix.word * 4, (value + base) & 0xFFFFFFFF)
    return bytes(out[:len(image.code)]), bytes(out[len(image.code):])
