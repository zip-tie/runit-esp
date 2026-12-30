"""The comparison of the descriptors with the C op tables (tools/descriptors/crosscheck.py, _ops.py, _structs.py).

Every test makes a small source tree: a contract LAMP (module 5) with its descriptor, and a driver BULB with an own op,
where the two agree. A test changes one side and reads what the comparison says.
"""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "descriptors"))

import _common  # noqa: E402
import _ops  # noqa: E402
import _structs  # noqa: E402
import crosscheck  # noqa: E402
import generate_enums  # noqa: E402

LAMP_H = """
MODULE_ID_DECLARE(MODULE_ID_LAMP, 0x05)  //@alias Lamp @description A lamp
MODULE_ID_DECLARE(MODULE_ID_OTHER, 0x06)  //@alias Other @description Another module
typedef struct __attribute__((packed)) {
} cmd_none_t;
typedef struct __attribute__((packed)) {
  uint8_t pin;  /**< The pin; not a field: uint32_t old; */
} lamp_key_t;
typedef struct __attribute__((packed)) {
  lamp_key_t key;
  int16_t level;
} lamp_level_t;
#define CONTRACT_LAMP_OPERATIONS(X, P)                              \\
  X(P, OP_LEVEL, 0x00, lamp_key_t, lamp_level_t, 0)                 \\
  X(P, OP_OFF,   0x01, cmd_none_t, lamp_key_t,   SYS_DEVICE_OP_ALWAYS) \\
  X(P, OP_XFER,  0x02, cmd_none_t, lamp_xfer_t,  SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_CONTRACT_DECLARE(CONTRACT_LAMP, MODULE_ID_LAMP)
enum { CONTRACT_LAMP_OP_CREATE = LAMP_CODE(MODULE_ID_LAMP, 0x07) };
#define LAMP_CODE(module, n) ((uint16_t)(((module) << 8) | (n)))
"""

BULB_C = """
SYS_DEVICE_TYPE_DECLARE(BULB, 0x0041)
enum { PIN_A = 0, PIN_B, BULB_PINS };
typedef struct __attribute__((packed)) {
  uint8_t bus;
  uint16_t pin[BULB_PINS];
} bulb_cfg_t;
#define OWN_BULB_OPERATIONS(X, P) X(P, OP_HEAT, 0x00, cmd_none_t, uint16_t, 0)
static const sys_device_op_t k_ops[] = {
    OP_ENTRY(CONTRACT_LAMP, OP_LEVEL), OP_ENTRY_W(CONTRACT_LAMP, OP_OFF),  // OP_ENTRY_R(CONTRACT_LAMP, OP_OFF)
    OP_ENTRY_W(CONTRACT_LAMP, OP_XFER), OP_ENTRY_R(OWN_BULB, OP_HEAT),
};
"""

PIN = {"id": "pin", "raw_type": "u8", "size": 1, "offset": 0}
LEVEL = {"id": "level", "raw_type": "i16", "size": 2, "offset": 1}

LAMP_JSON = {
    "id": "LAMP",
    "contract_id": 5,
    "commands": [
        {"id": "LEVEL", "op": 0, "symbol": "CONTRACT_LAMP_OP_LEVEL",
         "read": {"args": {"struct": "lamp_key_t", "fields": [PIN]}, "returns": {"fields": [PIN, LEVEL]}},
         "write": {"args": {"struct": "lamp_level_t", "fields": [PIN, LEVEL]}}},
        {"id": "OFF", "op": 1, "symbol": "CONTRACT_LAMP_OP_OFF", "write": {"args": {"fields": [PIN]}}},
        {"id": "CREATE", "op": 7, "symbol": "CONTRACT_LAMP_OP_CREATE", "write": {}},
    ],
}

BULB_JSON = {
    "id": "bulb",
    "type": {"symbol": "BULB_TYPE", "id": 0x41},
    "config": {"struct": "bulb_cfg_t", "fields": [
        {"id": "bus", "raw_type": "u8", "size": 1, "offset": 0},
        {"id": "pin_a", "raw_type": "u16", "size": 2, "offset": 1},
        {"id": "pin_b", "raw_type": "u16", "size": 2, "offset": 3},
    ]},
    "commands": [{"id": "heat", "op": 0, "symbol": "OWN_BULB_OP_HEAT", "read": {"returns": {"type": "u16"}}}],
}


class Tree(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        for name, value in (("ROOT", self.root), ("COMPONENTS_DIR", self.root / "components"),
                            ("PACKAGES_DIR", self.root / "packages")):
            patch = mock.patch.object(_common, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.header, self.source = LAMP_H, BULB_C
        self.lamp, self.bulb = (json.loads(json.dumps(d)) for d in (LAMP_JSON, BULB_JSON))
        self.forget()
        self.addCleanup(self.forget)  # the caches of this tree

    def forget(self):
        for module in (_common, _ops, _structs, generate_enums):
            for item in vars(module).values():
                if hasattr(item, "cache_clear"):
                    item.cache_clear()

    def change(self, side, old, new):
        text = getattr(self, side)
        self.assertEqual(1, text.count(old), old)
        setattr(self, side, text.replace(old, new))

    def write(self):
        folder = self.root / "components"
        folder.mkdir()
        (folder / "lamp.h").write_text(self.header, encoding="utf-8")
        (folder / "device_bulb.c").write_text(self.source, encoding="utf-8")
        (folder / "contract_lamp.json").write_text(json.dumps(self.lamp), encoding="utf-8")
        (folder / "device_bulb.json").write_text(json.dumps(self.bulb), encoding="utf-8")

    def problems(self):
        self.write()
        checker = crosscheck.Checker()
        checker.ops_check()
        return [p.replace("components/", "") for p in checker.problems]


class OpsCheck(Tree):
    def test_descriptors_that_agree_with_the_c_code_have_no_problem(self):
        self.assertEqual([], self.problems())

    def test_a_number_changed_in_the_table_is_told(self):
        self.change("header", "X(P, OP_OFF,   0x01", "X(P, OP_OFF,   0x03")
        self.assertEqual(["contract_lamp.json: commands/OFF/op: 1, but CONTRACT_LAMP_OP_OFF is 3 (lamp.h)"], self.problems())

    def test_a_number_changed_in_a_drivers_own_table_is_told(self):
        self.change("source", "OP_HEAT, 0x00", "OP_HEAT, 0x02")
        self.assertEqual(["device_bulb.json: commands/heat/op: 0, but OWN_BULB_OP_HEAT is 2 (device_bulb.c)"], self.problems())

    def test_a_number_of_an_op_outside_the_tables_is_told(self):
        self.lamp["commands"][2]["op"] = 8
        self.assertEqual(["contract_lamp.json: commands/CREATE/op: 8 of module 5, but CONTRACT_LAMP_OP_CREATE is 0x0507"], self.problems())

    def test_a_symbol_that_is_not_in_c_is_told_once_with_the_one_meant(self):
        self.lamp["commands"][0]["symbol"] = "LAMP_OP_LEVEL"
        self.assertEqual(["contract_lamp.json: commands/LEVEL/symbol: 'LAMP_OP_LEVEL' is no op in C (CONTRACT_LAMP_OP_LEVEL?)"], self.problems())

    def test_an_op_without_a_command_is_told_unless_it_is_local(self):
        del self.lamp["commands"][1]
        self.assertEqual(["lamp.h: CONTRACT_LAMP_OP_OFF: no descriptor has this op"], self.problems())

    def test_a_contract_of_another_module_is_told(self):
        self.change("header", "DECLARE(CONTRACT_LAMP, MODULE_ID_LAMP)", "DECLARE(CONTRACT_LAMP, MODULE_ID_OTHER)")
        self.assertEqual("contract_lamp.json: commands/LEVEL: of module 5, but CONTRACT_LAMP_OP_LEVEL is of MODULE_ID_OTHER (6)", self.problems()[0])

    def test_a_side_no_handler_is_registered_for_is_told(self):
        self.change("source", "OP_ENTRY(CONTRACT_LAMP, OP_LEVEL)", "OP_ENTRY_W(CONTRACT_LAMP, OP_LEVEL)")
        self.assertEqual(["contract_lamp.json: commands/LEVEL/read: no handler of CONTRACT_LAMP_OP_LEVEL is registered for it"], self.problems())

    def test_a_side_the_descriptor_leaves_out_is_told(self):
        del self.lamp["commands"][0]["read"]
        self.assertEqual(["contract_lamp.json: commands/LEVEL/read: missing: CONTRACT_LAMP_OP_LEVEL has a handler for it"], self.problems())

    def test_a_field_of_another_size_is_told(self):
        self.change("header", "int16_t level;", "int32_t level;")
        self.assertEqual([
            "contract_lamp.json: commands/LEVEL/write/args: 3 bytes, but lamp_level_t is 5 (lamp.h)",
            "contract_lamp.json: commands/LEVEL/write/args/level: lamp_level_t has no field of 2 bytes at 1",
            "contract_lamp.json: commands/LEVEL/read/returns: 3 bytes, but lamp_level_t is 5 (lamp.h)",
            "contract_lamp.json: commands/LEVEL/read/returns/level: lamp_level_t has no field of 2 bytes at 1",
        ], self.problems())

    def test_a_field_of_another_sign_is_told(self):
        self.lamp["commands"][0]["write"]["args"]["fields"][1]["raw_type"] = "u16"
        self.assertEqual(["contract_lamp.json: commands/LEVEL/write/args/level: u16, but lamp_level_t.level is i16"], self.problems())

    def test_a_field_with_another_name_is_told(self):
        self.lamp["commands"][0]["write"]["args"]["fields"][1]["id"] = "height"
        self.assertEqual(["contract_lamp.json: commands/LEVEL/write/args/height: the field at 1 of lamp_level_t is 'level'"], self.problems())

    def test_a_field_left_out_is_told(self):
        del self.lamp["commands"][0]["write"]["args"]["fields"][0]
        self.assertEqual(["contract_lamp.json: commands/LEVEL/write/args: 2 bytes, but lamp_level_t is 3 (lamp.h)"], self.problems())

    def test_a_struct_that_is_not_the_tables_is_told(self):
        self.lamp["commands"][0]["write"]["args"]["struct"] = "lamp_old_t"
        self.assertEqual(["contract_lamp.json: commands/LEVEL/write/args/struct: 'lamp_old_t', but the C type is lamp_level_t"], self.problems())

    def test_a_scalar_answer_of_another_type_is_told(self):
        self.bulb["commands"][0]["read"]["returns"]["type"] = "i32"
        self.assertEqual(["device_bulb.json: commands/heat/read/returns: i32, but the C type is uint16_t"], self.problems())

    def test_a_type_id_the_driver_does_not_declare_is_told(self):
        self.bulb["type"]["id"] = 0x42
        self.assertEqual(["device_bulb.json: type: BULB_TYPE = 66, but no driver declares it (SYS_DEVICE_TYPE_DECLARE)"], self.problems())

    def test_a_config_field_that_moved_is_told(self):
        self.change("source", "  uint8_t bus;\n", "  uint8_t bus;\n  uint8_t address;\n")
        self.assertEqual([
            "device_bulb.json: config: 5 bytes, but bulb_cfg_t is 6 (device_bulb.c)",
            "device_bulb.json: config/pin_a: bulb_cfg_t has no field of 2 bytes at 1",
            "device_bulb.json: config/pin_b: bulb_cfg_t has no field of 2 bytes at 3",
        ], self.problems())

    def test_a_row_that_cannot_be_read_fails(self):
        self.change("header", "X(P, OP_OFF,   0x01, cmd_none_t, lamp_key_t,", "X(P, OP_OFF,   0x01, cmd_none_t, struct lamp_key,")
        with mock.patch("sys.stderr"), self.assertRaises(SystemExit):
            self.problems()


class BlockCheck(Tree):
    def test_a_setting_that_does_not_say_where_it_is_kept_is_told(self):
        fields = [{"id": "gain", "type": "number", "raw_type": "u16", "offset": 4}, {"id": "mode", "type": "number", "raw_type": "u16"}]
        self.write()
        checker = crosscheck.Checker()

        checker.block(self.root / "block_glow.json", {"id": "glow", "integration": "core", "fields": fields})

        self.assertEqual(["block_glow.json: fields/mode: has no 'raw_type' and 'offset': where the block's state keeps it"], checker.problems)


class LacksCheck(Tree):
    """A second driver, STRIP, of the contract LAMP: it has no OFF, and does not publish the lamp's event."""

    def setUp(self):
        super().setUp()
        self.lamp["events"] = [{"id": "BURNT", "symbol": "LAMP_EV_BURNT"}]
        self.change("source", "static const", "err_h burnt(void) { return SYS_EVENT_PUBLISH(LAMP_EV_BURNT, 0, 0); }\nstatic const")
        self.bulb["contracts"] = ["LAMP"]
        self.strip = {"id": "strip", "contracts": ["LAMP"], "config": {"fields": [{"id": "pins"}]},
                      "lacks": [{"contract": "LAMP", "commands": ["OFF"], "events": ["BURNT"]}]}
        self.strip_source = "OP_ENTRY(CONTRACT_LAMP, OP_LEVEL),  // LAMP_EV_BURNT\nSYS_DEVICE_TYPE_DEFINE(STRIP)"

    def problems(self):
        self.write()
        for name, source, document in (("bulb", self.source, self.bulb), ("strip", self.strip_source, self.strip)):
            folder = self.root / "components" / name
            folder.mkdir()
            (folder / f"device_{name}.c").write_text(source, encoding="utf-8")
            (folder / f"device_{name}.json").write_text(json.dumps(document), encoding="utf-8")
        for name in ("device_bulb.c", "device_bulb.json"):
            (self.root / "components" / name).unlink()
        checker = crosscheck.Checker()
        checker.lacks_check()
        return [p.split("device_strip.json: ")[-1] for p in checker.problems]

    def test_what_is_said_as_the_driver_has_it_has_no_problem(self):
        self.assertEqual([], self.problems())

    def test_a_command_and_an_event_left_out_are_told(self):
        del self.strip["lacks"]
        self.assertEqual(["lacks: LAMP BURNT: the driver does not have it", "lacks: LAMP OFF:write: the driver does not have it"], self.problems())

    def test_a_side_the_driver_has_is_told(self):
        self.strip["lacks"][0]["commands"].append("LEVEL:read")
        self.assertEqual(["lacks: LAMP LEVEL:read: the driver has it"], self.problems())

    def test_a_name_the_contract_does_not_have_is_told(self):
        self.strip["lacks"][0]["commands"].append("OFF:read")
        self.assertEqual(["lacks/0: 'OFF:read' is no command of LAMP"], self.problems())

    def test_what_follows_the_wiring_of_a_driver_with_a_has_op_has_no_problem(self):
        entry = {"contract": "LAMP", "commands": ["LEVEL:read"], "unwired": {"field": "pins", "slots": [0]}}
        self.strip_source = self.strip_source.replace("TYPE_DEFINE(", "TYPE_DEFINE_HAS_OP(")
        self.strip["lacks"].append(entry)
        self.assertEqual([], self.problems())

    def test_wiring_said_of_a_driver_without_a_has_op_is_told(self):
        self.strip["lacks"].append({"contract": "LAMP", "commands": ["LEVEL:read"], "unwired": {"field": "pins", "slots": [0]}})
        self.assertEqual(["lacks/1: LEVEL:read does not follow the wiring: the driver has no has_op, or no such op"], self.problems())

    def test_a_has_op_nothing_is_said_of_is_told(self):
        self.strip_source = self.strip_source.replace("TYPE_DEFINE(", "TYPE_DEFINE_HAS_OP(")
        self.assertEqual(["lacks: the driver has a has_op: an `unwired` entry says which commands follow the wiring"], self.problems())


class Structs(Tree):
    def struct(self, name, header):
        self.header = header
        self.write()
        return _structs.struct(name)

    def test_fields_of_a_struct_that_is_not_packed_are_aligned(self):
        found = self.struct("t", "typedef struct {\n  uint8_t a;\n  uint32_t b;\n  uint16_t c;\n} t;\n")
        self.assertEqual(([0, 4, 8], 12), ([m.offset for m in found.members], found.size))

    def test_a_flexible_array_member_has_no_size(self):
        found = self.struct("t", "typedef struct __attribute__((packed)) {\n  uint8_t a;\n  uint8_t data[];\n} t;\n")
        self.assertEqual((["a"], 1), ([m.name for m in found.members], found.size))

    def test_a_field_of_an_enum_has_the_size_the_enum_says(self):
        found = self.struct("t", "typedef enum mode_e : uint8_t {\n  MODE_A = 0,\n} mode_e;\n"
                                 "typedef enum wide_e : uint16_t { WIDE_A = 0 } wide_e;\n"
                                 "typedef struct __attribute__((packed)) {\n  mode_e mode;\n  wide_e wide;\n} t;\n")
        self.assertEqual((["uint8_t", "uint16_t"], 3), ([m.ctype for m in found.members], found.size))

    def test_an_assert_with_another_size_fails(self):
        with mock.patch("sys.stderr"), self.assertRaises(SystemExit):
            self.struct("t", 'typedef struct {\n  uint8_t a;\n} t;\n_Static_assert(sizeof(t) == 2, "t");\n')

    def test_an_assert_that_is_a_sum_pins_nothing(self):
        found = self.struct("t", '#define HEAD 1\ntypedef struct {\n  uint8_t a[3];\n} t;\n_Static_assert(sizeof(t) == 2 + HEAD, "t");\n')
        self.assertEqual(3, found.size)


if __name__ == "__main__":
    unittest.main()
