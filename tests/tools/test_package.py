"""Packages (tools/package): the image, the checks an author meets, the interfaces and the kit.

The first classes need nothing. The last one builds real packages, so it needs the kit (`package.py kit`, from a built
firmware) and the compiler; without them it is skipped.
"""
import argparse
import json
import re
import shutil
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ESP = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ESP / "tools" / "package"))

import _api  # noqa: E402
import _build  # noqa: E402
import _check  # noqa: E402
import _image  # noqa: E402
import _kit  # noqa: E402
import package  # noqa: E402
from _image import CODE, CONST, ROW, Fix, ImageError, Use  # noqa: E402
from _kinds import Device  # noqa: E402

FIRST, SECOND = (0x1000, 0x2000, 0x1000000), (0x11000, 0x22000, 0x5000000)
DEVICES, CORE, SIMULATION = 0x2F, 0x3C, 0xE1  # module numbers
LOCAL = 2


class Linked:
    """A linked package, as the tool sees it: its code and constants as words."""

    def __init__(self, code, consts):
        self.parts = {".code": struct.pack(f"<{len(code)}I", *code), ".const": struct.pack(f"<{len(consts)}I", *consts)}

    def body(self, name):
        return self.parts[name]


def linked(at, plain=0xE7000036):
    """Code that points to a constant and into row 5 of interface 1 (4 bytes past its start: the half of a variable),
    constants that point to the code."""
    code_at, const_at, rows_at = at
    return Linked([const_at + 8, _image.row_stand_in(rows_at, 1, 5) + 4, plain], [0x00000044, code_at + 8, 7])


def image():
    code, consts, fixes = _image.derive(linked(FIRST), linked(SECOND), FIRST, SECOND)
    return _image.Image("esp32", 1, [Use(DEVICES, 1, 0, 0, 8), Use(CORE, 2, 6, 0, 0)], code, consts, fixes,
                        "example/lamp", (1, 2, 3), _image.DRIVER)


class TheImage(unittest.TestCase):
    def test_derive_finds_what_each_word_points_to(self):
        fixes = image().fixes

        self.assertEqual(fixes, [Fix(0, CONST, 0, 0), Fix(1, ROW, 1, 5), Fix(4, CODE, 0, 0)])

    def test_derive_leaves_offsets_instead_of_addresses(self):
        self.assertEqual(struct.unpack("<3I", image().code), (8, 4, 0xE7000036))
        self.assertEqual(struct.unpack("<3I", image().consts), (0x44, 8, 7))

    def test_derive_refuses_a_word_that_moves_with_nothing(self):
        with self.assertRaisesRegex(ImageError, "not on its own in a word"):
            _image.derive(linked(FIRST), linked(SECOND, plain=0xE7000037), FIRST, SECOND)

    def test_place_gives_the_addresses_of_the_board(self):
        code, consts = _image.place(image(), 0x42010000, 0x3C050000, lambda module, row: 0x40380000 + module * 256 + row)

        self.assertEqual(struct.unpack("<3I", code), (0x3C050008, 0x40383C09, 0xE7000036))
        self.assertEqual(struct.unpack("<3I", consts), (0x44, 0x42010008, 7))

    def test_an_image_is_read_as_it_was_written(self):
        self.assertEqual(_image.unpack(_image.pack(image())), image())

    def test_the_layout_is_the_one_of_package_h(self):
        data = _image.pack(image())

        self.assertEqual((_image.HEADER.size, _image.USE.size), (64, 12))
        self.assertEqual(data[:8], b"RPKG" + bytes([1, 1, 2, 1]))
        self.assertEqual(data[20:58], b"example/lamp".ljust(32, b"\0") + struct.pack("<3H", 1, 2, 3))
        self.assertEqual(data[64:76], bytes([DEVICES, 1, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0]))
        self.assertEqual(struct.unpack("<3I", data[-12:]), (0 | 1 << 18, 1 | 2 << 18 | 1 << 20 | 5 << 23, 4))

    def test_unpack_refuses_a_damaged_image(self):
        data = _image.pack(image())
        for at in (0, 5, 30, len(data) - 1):
            broken = bytearray(data)
            broken[at] ^= 1
            with self.subTest(at=at), self.assertRaises(ImageError):
                _image.unpack(bytes(broken))

    def test_unpack_refuses_a_cut_image(self):
        data = _image.pack(image())
        for size in (0, 63, len(data) - 4):
            with self.subTest(size=size), self.assertRaises(ImageError):
                _image.unpack(data[:size])

    def test_unpack_refuses_what_points_outside(self):
        cases = {"a row the module's count does not have": {"uses": [Use(CORE, 1, 5, 0, 0)] * 2},
                 "a module that is not there": {"uses": [Use(CORE, 1, 6, 0, 0)]},
                 "a word past the constants": {"fixes": [Fix(6, CODE, 0, 0)]},
                 "entries past the constants": {"uses": [Use(CORE, 1, 6, 8, 8)] * 2}}
        for name, change in cases.items():
            with self.subTest(name), self.assertRaises(ImageError):
                _image.unpack(_image.pack(image()._replace(**change)))


class ADevice(unittest.TestCase):
    def problems(self, *, author="example", number=0x4445, said=0x4445, size=2, ops=None, commands=(), fields=()):
        descriptor = {"id": "lm75", "type_id": said, "config": {"size": size, "fields": list(fields)},
                      "commands": list(commands)}
        return "; ".join(Device.problems(author, descriptor, {"number": number, "cfg_size": 2, "ops": ops or {}},
                                         {"SYS_DEVICE_OP_LOCAL": LOCAL}))

    def test_the_number_comes_from_the_name(self):
        self.assertEqual(Device.number("example", "lm75"), 0x4445)  # stored in projects: never another

    def test_a_driver_that_agrees_passes(self):
        self.assertEqual(self.problems(ops={0xFF00: (True, False, 0), 0xFF01: (False, True, LOCAL),
                                            0x2F01: (False, True, 0)}, commands=[{"op": 0, "read": {}}]), "")

    def test_what_is_in_the_firmware_keeps_its_number(self):
        self.assertEqual(self.problems(author="runit", number=0x44, said=0x44), "")
        self.assertIn("IDs under 0x4000", self.problems(author="runit"))

    def test_what_differs_is_named(self):
        cases = {
            "the type ID of example/lm75 is 0x4445": {"number": 0x4446},
            "config.size is 3": {"size": 3},
            "own op 0x00 is not in the descriptor": {"ops": {0xFF00: (True, False, 0)}},
            "command 0x01 is not an op": {"commands": [{"op": 1, "write": {}}]},
            "the driver has read, the descriptor write": {"ops": {0xFF00: (True, False, 0)},
                                                          "commands": [{"op": 0, "write": {}}]},
            "starts inside": {"fields": [{"id": "a", "offset": 0, "size": 2}, {"id": "b", "offset": 1, "size": 1}]},
            "past the create struct": {"fields": [{"id": "a", "offset": 0, "size": 4}]},
        }
        for message, change in cases.items():
            with self.subTest(message):
                self.assertIn(message, self.problems(**change))


DEVICE = {"id": "lamp", "config": {"fields": [{"id": "i2c_bus"}, {"id": "pin[0]"}]}, "commands": [
    {"id": "level", "op": 1, "write": {"args": {"fields": [{"id": "percent"}]}}, "read": {"returns": {"type": "u8"}}},
    {"id": "off", "op": 2, "write": {}},
    {"id": "all", "op": 3, "write": {"args": {"fields": [{"id": f"v{i}"} for i in range(7)]}}}]}


class WhatIsBesideTheCode(unittest.TestCase):
    """The rules a schema cannot say (_check.py)."""

    def block(self, *variants, **change):
        block = {"integration": "device", "device": {"device_type": "lamp"}, "variants": list(variants)}
        return "; ".join(_check.block_problems({**block, **change}, {"lamp": DEVICE}))

    def part(self, drawing="<path d=\"M0 0\"/>", pins=("power.GND", "i2c_bus.sda", "pin[0]", "nc.OS"), device="lamp"):
        part = {"device": device, "drawing": [drawing, {"is": "chip"}], "connectors": [{"id": "j", "pins": list(pins)}]}
        return "; ".join(_check.part_problems(part, {"lamp": DEVICE}))

    def guide(self, text):
        return "; ".join(_check.guide_problems(text, {"wires.png"}))

    def test_a_block_that_fits_its_device_passes(self):
        idle = {"id": "idle", "options": [{"value": 0, "alias": "Hold"}, {"value": 0xFF02, "alias": "Off"}]}

        self.assertEqual(self.block({"id": "a", "op": "level", "dir": "write", "args": {"percent": {}}},
                                    {"id": "b", "op": "level", "dir": "read", "returns": {"result": {}}},
                                    {"id": "c", "op": "off"}, fields=[idle]), "")

    def test_what_of_a_block_does_not_fit_is_named(self):
        cases = {
            "has to be \"device\"": ((), {"integration": "custom"}),
            "is none of this package": ((), {"device": {"device_type": "servo"}}),
            "op dim is no command": (({"id": "a", "op": "dim"},), {}),
            "say with \"dir\"": (({"id": "a", "op": "level"},), {}),
            "volume is no argument": (({"id": "a", "op": "level", "dir": "write", "args": {"volume": {}}},), {}),
            "volume is no value": (({"id": "a", "op": "level", "dir": "read", "returns": {"volume": {}}},), {}),
            "takes 7 values": (({"id": "a", "op": "all"},), {}),
            "idle option Off": ((), {"fields": [{"id": "idle", "options": [{"value": 0xFF09, "alias": "Off"}]}]}),
        }
        for message, (variants, change) in cases.items():
            with self.subTest(message):
                self.assertIn(message, self.block(*variants, **change))

    def test_a_drawing_holds_shapes_and_pins_of_the_device(self):
        self.assertEqual(self.part(), "")
        self.assertIn("is none of this package", self.part(device="servo"))
        self.assertIn("mosi.x is no setting", self.part(pins=("mosi.x",)))
        for drawing in ("<image href=\"https://a.b/c.png\"/>", "<script>1</script>", "<path onclick=\"x()\"/>",
                        "<path style=\"fill:red\"/>"):
            with self.subTest(drawing):
                self.assertIn("is not allowed", self.part(drawing))

    def test_a_guide_is_a_page_with_its_own_style_and_script(self):
        self.assertEqual(self.guide("<h1>Lamp</h1><p style=\"x\">A <a href=\"https://a.b\">lamp</a><br><img src=\"wires.png\" alt=\"\"></p>"
                                    "<style>p { margin: 0 }</style><input type=\"range\"><script>if (1 < 2) go('<p>')</script>"), "")
        cases = {"<iframe> is not allowed": "<iframe></iframe>", "<link> is not allowed": "<link rel=\"x\">",
                 "is not https": "<a href=\"javascript:x()\">a</a>", "other.png is not in the folder": "<img src=\"other.png\">",
                 "lib.js is not in the folder": "<script src=\"lib.js\"></script>",
                 "<p> is not closed": "<p>a", "closes nothing": "<p>a</div>", "part of a page": "<!doctype html><p>a</p>"}
        for message, text in cases.items():
            with self.subTest(message):
                self.assertIn(message, self.guide(text))


class TheReference(unittest.TestCase):
    HEADER = """/**
 * @file lamp.h
 */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- Inside ---- */

/** @brief Not given. */
void lamp_boot(void);

/* ---- Lamps ---- */

/** @brief Turns it on. */
void lamp_on(uint8_t percent,
             int fade);
/** @brief Off is on with 0. */
static inline void lamp_off(void) {
  lamp_on(0, 0);
}
#define LAMP__REST 1
/** @brief The ops. */
#define LAMP_OPS(X) \\
  X(ON)             \\
  X(OFF)
/** @brief Tries. */
#define LAMP_TRY(call) \\
  do { call; } while (0)
extern const int lamp_most, lamp_least;
#ifdef __cplusplus
}
#endif
"""

    def test_it_has_what_a_package_can_call_and_nothing_else(self):
        text = _api.header(self.HEADER, {"lamp_on", "lamp_most"})

        self.assertEqual(text, """/**
 * @file lamp.h
 */

/* ---- Lamps ---- */

/** @brief Turns it on. */
void lamp_on(uint8_t percent,
             int fade);

/** @brief Off is on with 0. */
void lamp_off(void);

/** @brief The ops. */
#define LAMP_OPS(X)
  X(ON)
  X(OFF)

/** @brief Tries. */
#define LAMP_TRY(call)

extern const int lamp_most, lamp_least;""")


class TheInterfaces(unittest.TestCase):
    def test_a_flag_of_the_firmware_is_read_from_a_define_and_from_an_enum(self):
        self.assertEqual([3, 4, 2], [_kit.macro(text, "A_FLAG") for text in
                                     ("#define A_FLAG 3u  // x\n", "#define A_FLAG (1u << 2)\n", "  A_FLAG  = 1u << 1,  /**< x */\n")])
        header = (ESP / "components" / "sys" / "sys_device" / "sys_device.h").read_text(encoding="utf-8")
        self.assertEqual(LOCAL, _kit.macro(header, "SYS_DEVICE_OP_LOCAL"))

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "package_abi.json"
        self.check(["a", "b"])

    def check(self, rows, headers="one", version=1, accept=False):
        face = {"name": "LAMP", "version": version, "rows": rows, "headers": {"esp32": headers}}
        _kit.check_record(self.path, face, accept)

    def test_the_firmware_has_the_cores_and_the_devices(self):
        faces = {face["module"]: face for face in _kit.interfaces(ESP / "components")}

        self.assertEqual(sorted(faces), [DEVICES, CORE])
        self.assertEqual((faces[DEVICES]["set"], faces[DEVICES]["rows"][0]), ("sys_device_types", "sys_device_write"))
        self.assertEqual((faces[CORE]["set"], faces[CORE]["rows"][0]), (None, "err__new"))

    def test_a_new_row_goes_at_the_end(self):
        self.check(["a", "b", "c"])

        self.assertEqual(json.loads(self.path.read_text())["rows"], ["a", "b", "c"])

    def test_a_moved_row_is_refused_until_the_version_is_raised(self):
        with self.assertRaisesRegex(ImageError, "LAMP_VERSION"):
            self.check(["b", "a"], accept=True)

        self.check(["b", "a"], version=2)

    def test_changed_headers_have_to_be_accepted(self):
        with self.assertRaisesRegex(ImageError, "--accept"):
            self.check(["a", "b"], headers="two")

        self.check(["a", "b"], headers="two", accept=True)
        self.check(["a", "b"], headers="two")


def kit():
    try:
        return _kit.Kit(ESP / "dist" / "package-kit")
    except ImageError:
        return None


@unittest.skipUnless(kit(), "needs the kit (package.py kit) and the xtensa compiler")
class APackage(unittest.TestCase):
    """Real ones, built with the kit alone. Every build also checks its image against the linker's own."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder, self.kit = Path(folder.name), kit()

    def template(self, *swaps):
        shutil.copytree(ESP / "tools" / "package" / "template" / "device", self.folder / "lm75")
        source = self.folder / "lm75" / "device_lm75.c"
        text = source.read_text(encoding="utf-8")
        for old, new in swaps:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        source.write_text(text, encoding="utf-8")
        return self.folder / "lm75"

    def build(self, folder):
        return _build.build(folder, self.kit, self.folder / "out")

    def test_the_template_builds_without_a_warning(self):
        path, record, warnings = self.build(self.template())

        self.assertEqual((path.name, sorted(record["images"]), warnings),
                         ("example-lm75-1.0.0.runitpkg", ["esp32", "esp32s3", "simulated-esp32", "simulated-esp32s3"], []))
        self.assertEqual(record["contents"], {"block": ["lm75"], "part": ["lm75"], "simulation": ["lm75"], "guide": ["guide.html"]})
        self.assertEqual([(entry["kind"], entry["number"]) for entry in record["holds"]], [("device", 0x4445)])

    def test_the_same_sources_give_the_same_file(self):
        folder = self.template()

        self.assertEqual(self.build(folder)[0].read_bytes(), self.build(folder)[0].read_bytes())

    def test_a_new_package_builds_under_its_own_name(self):
        folder = self.folder / "mine"

        with mock.patch("builtins.print"):
            package.new(argparse.Namespace(kind="device", name="anna/bme280", dir=folder))

        self.assertEqual(self.build(folder)[0].name, "anna-bme280-1.0.0.runitpkg")
        descriptor = json.loads((folder / "device_bme280.json").read_text(encoding="utf-8"))
        self.assertEqual((descriptor["type_id"], descriptor["datasheet"]),
                         (0x4137, "https://www.ti.com/lit/ds/symlink/lm75b.pdf"))

    def test_the_model_is_an_image_for_the_simulated_board_of_each_chip(self):
        with zipfile.ZipFile(self.build(self.template())[0]) as pack:
            images = {name: _image.unpack(pack.read(f"bin/{name}.bin"))
                      for name in ("esp32", "esp32s3", "simulated-esp32", "simulated-esp32s3")}

        for chip in ("esp32", "esp32s3"):
            driver, model = images[chip], images[f"simulated-{chip}"]
            with self.subTest(chip):
                self.assertEqual((driver.role, model.role), (_image.DRIVER, _image.SIMULATION))
                self.assertEqual((model.chip, model.name, model.version), (chip, "example/lm75", (1, 0, 0)))
                self.assertIn(SIMULATION, [use.module for use in model.uses if use.entries_size])
                self.assertNotIn(SIMULATION, [use.module for use in driver.uses])

    def test_a_package_for_one_chip_has_the_model_for_that_one(self):
        folder = self.template()
        manifest = json.loads((folder / "runit-package.json").read_text(encoding="utf-8"))
        (folder / "runit-package.json").write_text(json.dumps({**manifest, "chips": ["esp32"]}), encoding="utf-8")

        self.assertEqual(sorted(self.build(folder)[1]["images"]), ["esp32", "simulated-esp32"])

    def test_an_image_fills_a_place_on_the_board_and_is_not_over_it(self):
        folder = self.template()
        size = self.build(folder)[1]["images"]["esp32s3"]["size"]

        self.kit.chips["esp32s3"]["image_max"] = size
        self.build(folder)
        self.kit.chips["esp32s3"]["image_max"] = size - 4
        with self.assertRaisesRegex(ImageError, f"for esp32s3 takes {size} B and a place on a board has {size - 4} B"):
            self.build(folder)

    def test_a_model_belongs_to_a_device_type_of_the_package(self):
        folder = self.template()
        source = folder / "sim_lm75.c"
        source.write_text(source.read_text(encoding="utf-8").replace("0x4445", "0x4446"), encoding="utf-8")

        with self.assertRaisesRegex(ImageError, "for no device type of this package"):
            self.build(folder)

    def test_a_driver_has_nothing_of_the_simulation(self):
        folder = self.template(("static err_h set_config", "extern void sim_lock(void);\nstatic err_h set_config"),
                               ("  c->temperature.state = SYS_SENSOR_NOT_YET;\n", "  sim_lock();\n"))

        with self.assertRaisesRegex(ImageError, "not given to packages: sim_lock"):
            self.build(folder)

    def test_a_package_can_hold_two_device_types(self):
        folder = self.template()
        for name in ("device_lm75.c", "device_lm75.json"):
            text = (folder / name).read_text(encoding="utf-8")
            number = Device.number("example", "lm76")
            for old, new in (("LM75", "LM76"), ("lm75", "lm76"), ("0x4445", f"0x{number:04X}"), ("17477", str(number))):
                text = text.replace(old, new)
            (folder / name.replace("75", "76")).write_text(text, encoding="utf-8")

        record = self.build(folder)[1]

        self.assertEqual({entry["id"] for entry in record["holds"]}, {"lm75", "lm76"})

    def test_everything_given_can_be_used(self):
        path = self.build(ESP / "tests" / "tools" / "package_every")[0]

        names = {(face["module"], row): name for face in self.kit.interfaces for row, name in enumerate(face["rows"])}
        given = set(self.kit.rows_for("esp32s3"))
        self.assertEqual(given, set(self.kit.rows_for("esp32")))
        with zipfile.ZipFile(path) as pack:
            for chip in ("esp32", "esp32s3"):
                made = _image.unpack(pack.read(f"bin/{chip}.bin"))
                used = {names[made.uses[fix.use].module, fix.row] for fix in made.fixes if fix.kind == ROW}
                self.assertEqual(given - used, set(), chip)

    def test_the_kit_says_everything_it_gives(self):
        text = (self.kit.root / "API.md").read_text(encoding="utf-8")
        inside = {"err__new", "__atomic_exchange_4", "board_timer_start", "board_timer_stop"}  # called by macros and wrappers

        self.assertEqual({name for name in self.kit.rows if not re.search(rf"\b{name}\b", text)} - inside, set())

    def test_the_library_lists_every_driver_and_what_two_have_alike(self):
        folder = self.template()
        shutil.copytree(folder, self.folder / "again")
        drivers = [ESP / "packages" / name for name in ("dac53202", "power_mux")]

        rows, problems = _build.library([*drivers, folder, self.folder / "again"], self.kit, self.folder / "library")

        self.assertEqual({row["name"] for row in rows}, {"runit/dac53202", "runit/power_mux", "example/lm75"})
        self.assertEqual(len(problems), 2)  # its name and its number
        listed = json.loads((self.folder / "library" / "library.json").read_text(encoding="utf-8"))
        self.assertEqual(listed["packages"], rows)

    def test_a_package_that_left_the_library_leaves_no_file(self):
        folder, out = self.template(), self.folder / "library"
        gone = _build.library([ESP / "packages" / "power_mux", folder], self.kit, out)[0]
        rows = _build.library([folder], self.kit, out)[0]

        self.assertEqual({path.name for path in out.glob("*.runitpkg")}, {rows[0]["file"]})
        self.assertEqual(len(gone), 2)

    def test_what_a_package_cannot_have_is_explained(self):
        cases = {
            "static variables: s_count": ("  c->alarm_mC = *args;\n", "  static int s_count;\n  s_count++;\n  c->alarm_mC = *args + s_count;\n"),
            "not given to packages: vTaskDelay": ("  c->temperature.state = SYS_SENSOR_NOT_YET;\n",
                                                  "  extern void vTaskDelay(int);\n  vTaskDelay(1);\n"),
            "keeps something between calls": ("  c->hot = false;\n", "  c->hot = rand() == 0;\n"),
            "before the board starts": ("#define I2C_SPEED_HZ ",
                                        "__attribute__((constructor)) static void early(void) { err_report(NULL); }\n"
                                        "#define I2C_SPEED_HZ "),
            "0 SYS_DEVICE_TYPE_DEFINE, 1 descriptors": ("SYS_DEVICE_TYPE_DEFINE(LM75, lm75_cfg_t, create, suspend, "
                                                        "resume, k_ops)", ""),
            "does not compile": ("#define COOLED_BY_mC    1000", ""),
        }
        for message, swap in cases.items():
            with self.subTest(message):
                folder = self.template(swap)
                with self.assertRaisesRegex(ImageError, message):
                    self.build(folder)
                shutil.rmtree(folder)


if __name__ == "__main__":
    unittest.main()
