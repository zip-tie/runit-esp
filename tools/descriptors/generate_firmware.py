"""Publishes C-derived wire constants, struct layouts, lookup tables and LVGL metadata as one JSON: <bundle>/common/firmware.json.

Reads existing C headers and sources directly under components/ (and managed_components/lvgl__lvgl/ when present) so the
app never duplicates C constants, struct offsets or opcode stack tables by hand, without requiring changes to C code.

Output: <bundle>/common/firmware.json (generated: do not edit), checked by schemas/firmware.schema.json

Usage: python tools/descriptors/generate_firmware.py [--check] [--out DIR]
"""
import re
from pathlib import Path

from _blocks import DEVICE_OP_BLOCK, block_numbers
from _common import BUNDLE, COMPONENTS_DIR, ROOT, fail, publish, read, rel, schema_ref
from _structs import C_SCALARS, Struct, strip_comments, struct, struct_sizes
from generate_enums import evaluate

OUT = BUNDLE / "common" / "firmware.json"
SCHEMA_VERSION = 1

# 32-bit ESP target (Xtensa LX7 / LX6): pointer size is 4 bytes (VM_PTR_32 == 1, VM_PTR_SHIFT == 2).
TARGET_POINTER_SIZE = 4

ARG_KIND = {
    "VM_EXPR_ARG_NONE": "none",
    "VM_EXPR_ARG_INPUT": "input",
    "VM_EXPR_ARG_CONST": "const",
}


def read_rel(path_str: str) -> tuple[Path, str]:
    path = ROOT / path_str
    if not path.exists():
        fail(f"generate_firmware.py: expected C file not found: {path_str}")
    return path, read(path)


def extract_int_define(path_str: str, name: str, env: dict[str, int] | None = None) -> int:
    _, text = read_rel(path_str)
    m = re.search(rf"^[ \t]*#define[ \t]+{re.escape(name)}[ \t]+(.+?)[ \t]*(?://.*|/\*.*)?$", text, re.MULTILINE)
    if not m:
        fail(f"{path_str}: #define {name} not found")
    return evaluate(m.group(1).strip(), env or {}, f"{path_str}: {name}")


def extract_str_define(path_str: str, name: str) -> str:
    _, text = read_rel(path_str)
    m = re.search(rf'^[ \t]*#define[ \t]+{re.escape(name)}[ \t]+"([^"]*)"', text, re.MULTILINE)
    if not m:
        fail(f"{path_str}: string #define {name} not found")
    return m.group(1)


def extract_enum_value(path_str: str, name: str, env: dict[str, int] | None = None) -> int:
    _, text = read_rel(path_str)
    clean = strip_comments(text)
    m = re.search(rf"\b{re.escape(name)}\s*=\s*([^,}}\n]+)", clean)
    if not m:
        fail(f"{path_str}: enum constant {name} not found")
    return evaluate(m.group(1).strip(), env or {}, f"{path_str}: {name}")


def extract_static_assert_size(path_str: str, type_name: str, env: dict[str, int] | None = None) -> int | None:
    _, text = read_rel(path_str)
    m = re.search(rf"_Static_assert\s*\(\s*sizeof\s*\(\s*(?:struct\s+)?{re.escape(type_name)}\s*\)\s*==\s*([^,&]+)", text)
    if not m:
        return None
    return evaluate(m.group(1).strip(), env or {}, f"{path_str}: sizeof({type_name})")


def struct_fields(sdef: Struct, base: int = 0) -> list[dict]:
    """The fields of a struct, those of a struct in it in its place."""
    fields = []
    for m in sdef.members:
        if m.struct is not None:
            if m.count is not None:
                fail(f"{sdef.path}: {m.name}: an array of structs has no field of its own to publish")
            fields += struct_fields(m.struct, base + m.offset)
            continue
        kind = C_SCALARS[m.ctype][0]
        if m.count is None:
            kind = "u8" if m.ctype == "char" else kind
        elif m.ctype == "uint8_t":
            kind = "bytes"
        fields.append({"name": m.name, "type": kind, "offset": base + m.offset, "size": m.size,
                       **({} if m.count is None else {"count": m.count})})
    return fields


def parse_struct(name: str) -> dict:
    sdef = struct(name)
    if sdef is None:
        fail(f"generate_firmware.py: typedef struct {name} not found")
    return {"size": sdef.size, "packed": sdef.packed, "source_file": sdef.path, "fields": struct_fields(sdef)}


def extract_expr_op_table(path_str: str, table_name: str, prefix: str) -> dict[str, dict]:
    _, text = read_rel(path_str)
    m = re.search(rf"{re.escape(table_name)}\s*\[[^\]]*\]\s*=\s*\{{(.*?)\}};", text, re.DOTALL)
    if not m:
        fail(f"{path_str}: opcode table {table_name} not found")
    body = strip_comments(m.group(1))
    entries = {}
    for em in re.finditer(r"\[\s*(" + re.escape(prefix) + r"\w+)\s*\]\s*=\s*\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(VM_EXPR_ARG_\w+)\s*\}", body):
        op_name = em.group(1).removeprefix(prefix)
        arg = ARG_KIND.get(em.group(4))
        if arg is None:
            fail(f"{path_str}: unknown arg kind `{em.group(4)}` for {em.group(1)}")
        entries[op_name] = {"pops": int(em.group(2)), "pushes": int(em.group(3)), "arg": arg}
    if not entries:
        fail(f"{path_str}: no entries parsed from {table_name}")
    return entries


def extract_vm_obj_widths(ptr_wire_size: int) -> dict[str, dict[str, int]]:
    path_str = "components/vm/vm_core/obj/vm_obj.h"
    _, text = read_rel(path_str)
    # The macro's terms: (<shift> << (2 * VM_OBJ_<TYPE>)), one for each type wider than a byte.
    m = re.search(r"#define\s+VM_OBJ_TYPE_SHIFTS\s*\\\n([^\n]*)", text)
    if not m:
        fail(f"{path_str}: VM_OBJ_TYPE_SHIFTS not found")
    body = strip_comments(m.group(1))
    shifts = {}
    env = {"VM_PTR_SHIFT": 2}  # 32-bit target: 1 << 2 == 4 bytes
    for em in re.finditer(r"\((\w+)\s*<<\s*\(2\s*\*\s*(VM_OBJ_\w+)\)\)", body):
        shifts[em.group(2)] = evaluate(em.group(1), env, f"{path_str}: {em.group(2)}")
    if len(shifts) != body.count("<<"):
        fail(f"{path_str}: VM_OBJ_TYPE_SHIFTS has a term that is not (<shift> << (2 * VM_OBJ_<TYPE>))")

    mapping = (
        ("ptr", "VM_OBJ_PTR"),
        ("u8", "VM_OBJ_U8"),
        ("u32", "VM_OBJ_U32"),
        ("i32", "VM_OBJ_I32"),
        ("f32", "VM_OBJ_F"),
        ("bool", "VM_OBJ_B"),
        ("str", "VM_OBJ_STR"),
    )
    out = {}
    for key, sym in mapping:
        mem = 1 << shifts.get(sym, 0)
        wire = ptr_wire_size if key == "ptr" else mem
        out[key] = {"wire": wire, "mem": mem}
    return out


def extract_text_formats() -> dict[str, int]:
    path_str = "components/vm/vm_core/obj/vm_text.h"
    _, text = read_rel(path_str)
    m = re.search(r"typedef\s+enum[^{;]*\{([^{}]*)\}\s*vm_text_format_e\s*;", text, re.DOTALL)
    if not m:
        fail(f"{path_str}: vm_text_format_e not found")
    body = strip_comments(m.group(1))
    out = {}
    val = -1
    for line in body.split(","):
        line = line.strip()
        if not line:
            continue
        em = re.match(r"^(VM_TEXT_\w+)(?:\s*=\s*(.+))?$", line)
        if not em:
            continue
        name = em.group(1)
        val = evaluate(em.group(2).strip(), {}, f"{path_str}: {name}") if em.group(2) else val + 1
        if name.endswith("_CNT"):
            continue
        key = name.removeprefix("VM_TEXT_").lower()
        out[key] = val
    if not out:
        fail(f"{path_str}: no members in vm_text_format_e")
    return out


def extract_lvgl() -> dict:
    dpi = extract_int_define("components/sys/display/sys_render/lvgl_impl/lv_conf.h", "LV_DPI_DEF")

    # LVGL managed component headers (present after idf.py reconfigure/build; fall back to LVGL 9.3 defaults if absent).
    lvgl_dir = ROOT / "managed_components" / "lvgl__lvgl" / "src"
    led_bright_min = 80
    led_h = lvgl_dir / "widgets" / "led" / "lv_led.h"
    if led_h.exists():
        m = re.search(r"^\s*#\s*define\s+LV_LED_BRIGHT_MIN\s+(\d+)", read(led_h), re.MULTILINE)
        if m:
            led_bright_min = int(m.group(1))

    chart_points = 10
    chart_c = lvgl_dir / "widgets" / "chart" / "lv_chart.c"
    if chart_c.exists():
        m = re.search(r"^\s*#\s*define\s+LV_CHART_POINT_CNT_DEF\s+(\d+)", read(chart_c), re.MULTILINE)
        if m:
            chart_points = int(m.group(1))

    font_heights = {"12": 15, "14": 16, "16": 18, "24": 27}
    for px in ("12", "14", "16", "24"):
        font_c = lvgl_dir / "font" / f"lv_font_montserrat_{px}.c"
        if font_c.exists():
            m = re.search(r"\.line_height\s*=\s*(\d+)", read(font_c))
            if m:
                font_heights[px] = int(m.group(1))

    return {
        "dpi": dpi,
        "led_bright_min": led_bright_min,
        "chart_point_cnt_def": chart_points,
        "font_line_heights": font_heights,
    }


def extract_ble_scan_row() -> dict:
    sdef = parse_struct("scan_peer_t")
    sdef["packed"] = True  # serialized byte-by-byte on the wire (1 + 6 + 1 + SCAN_NAME_MAX)
    return sdef


def build_firmware() -> dict:
    sizes = struct_sizes()

    vm_dev_fields_max = extract_int_define("components/vm/vm_blocks/device-contract/vm_block_device.h", "VM_DEV_FIELDS_MAX")
    vm_obj_ptr_wire = extract_int_define("components/vm/vm_core/obj/vm_obj.h", "VM_OBJ_PTR_WIRE_SIZE")

    constants: dict[str, int | str] = {
        "BOARD_NAME_SIZE": extract_int_define("components/core/board_id/board_id.h", "BOARD_NAME_SIZE"),
        "BOARD_TIME_SET_AFTER_MS": extract_int_define("components/core/time/board_time.h", "BOARD_TIME_SET_AFTER_MS"),
        "CRC32_POLY": 0xEDB88320,  # IEEE 802.3 reflected polynomial (esp_rom_crc32_le in components/core/crc/esp/crc_esp.c)
        "OPS_SIDE_READ": extract_int_define("components/sys/sys_device/registry/sys_device_registry.c", "SIDE_READ"),
        "OPS_SIDE_WRITE": extract_int_define("components/sys/sys_device/registry/sys_device_registry.c", "SIDE_WRITE"),
        "POINTER_SIZE": TARGET_POINTER_SIZE,
        "PROVIDER_MQTT_OP_PUB_TOPIC": extract_int_define("components/providers/provider_mqtt/provider_mqtt.h", "PROVIDER_MQTT_OP_PUB_TOPIC"),
        "PROVIDER_MQTT_OP_SUB_TOPIC": extract_int_define("components/providers/provider_mqtt/provider_mqtt.h", "PROVIDER_MQTT_OP_SUB_TOPIC"),
        "PROVIDER_MQTT_TOPIC_MAX": extract_int_define("components/providers/provider_mqtt/provider_mqtt.h", "PROVIDER_MQTT_TOPIC_MAX"),
        "RUNIT_MQTT_TOPIC_BRIDGE": extract_str_define("components/app/runit/runit_ids.h", "RUNIT_MQTT_TOPIC_BRIDGE"),
        "RUNIT_MQTT_TOPIC_LOGS": extract_str_define("components/app/runit/runit_ids.h", "RUNIT_MQTT_TOPIC_LOGS"),
        "RUNIT_MQTT_TOPIC_SESSION": extract_str_define("components/app/runit/runit_ids.h", "RUNIT_MQTT_TOPIC_SESSION"),
        "RUNIT_MQTT_TOPIC_TELEMETRY": extract_str_define("components/app/runit/runit_ids.h", "RUNIT_MQTT_TOPIC_TELEMETRY"),
        "RUNIT_PROVIDER_BLE": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_BLE"),
        "RUNIT_PROVIDER_BLE_BRIDGE": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_BLE_BRIDGE"),
        "RUNIT_PROVIDER_BLE_LOGS": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_BLE_LOGS"),
        "RUNIT_PROVIDER_BLE_TELEMETRY": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_BLE_TELEMETRY"),
        "RUNIT_PROVIDER_CONSOLE": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_CONSOLE"),
        "RUNIT_PROVIDER_MQTT": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_MQTT"),
        "RUNIT_PROVIDER_MQTT_BRIDGE": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_MQTT_BRIDGE"),
        "RUNIT_PROVIDER_MQTT_LOGS": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_MQTT_LOGS"),
        "RUNIT_PROVIDER_MQTT_TELEMETRY": extract_int_define("components/app/runit/runit_ids.h", "RUNIT_PROVIDER_MQTT_TELEMETRY"),
        "SYS_DEVICE_COUNT": extract_int_define("components/sys/sys_device/sys_device.h", "SYS_DEVICE_COUNT"),
        "SYS_SCREEN_RADIUS_ROUND": extract_int_define("components/sys/display/sys_screen/sys_screen.h", "SYS_SCREEN_RADIUS_ROUND"),
        "SYS_WATCH_ENTRY_HEAD": extract_int_define("components/sys/sys_watch/internal/sys_watch_internal.h", "SYS_WATCH_ENTRY_HEAD"),
        "UART_PROVIDER_BASE": extract_int_define("components/providers/provider_uart/provider_uart.c", "AUTO_BASE"),
        "VM_BLOCK_TEXT_MAX": extract_int_define("components/vm/vm_blocks/core/text/vm_block_text.c", "VM_BLOCK_TEXT_MAX"),
        # The state of the block for any device type's own command: vm_block_device_data_t, the command's row, its address.
        "VM_BLK_DEVICE_OP": block_numbers()[0][DEVICE_OP_BLOCK],
        "VM_DEVICE_OP_ADDRESS": sizes["vm_block_device_data_t"] + sizes["vm_dev_op_t"],
        "VM_DEVICE_OP_ROW": sizes["vm_block_device_data_t"],
        "VM_DEVICE_OP_STATE": sizes["vm_block_device_op_data_t"],
        "VM_DEV_FIELDS_MAX": vm_dev_fields_max,
        "VM_DEV_RESULTS_MAX": extract_int_define("components/vm/vm_blocks/device-contract/vm_block_device.h", "VM_DEV_RESULTS_MAX"),
        "VM_EXPR_CONST_SIZE": extract_static_assert_size("components/vm/vm_blocks/core/expr_core/vm_expr_core.h", "vm_expr_k_t") or 4,
        "VM_EXPR_STACK_MAX": extract_int_define("components/vm/vm_blocks/core/expr_core/vm_expr_core.h", "VM_EXPR_STACK_MAX"),
        "VM_ID_NONE": extract_int_define("components/vm/vm_core/obj/vm_obj.h", "VM_ID_NONE"),
        "VM_OBJ_HEAD_WIRE_SIZE": extract_int_define("components/vm/vm_core/obj/vm_obj.h", "VM_OBJ_HEAD_WIRE_SIZE"),
        "VM_OBJ_MEM_HEAD_SIZE": extract_int_define("components/vm/vm_core/obj/vm_obj.h", "VM_OBJ_MEM_HEAD_SIZE"),
        "VM_OBJ_NAME_MAX": extract_int_define("components/vm/vm_core/obj/vm_obj.h", "VM_OBJ_NAME_MAX"),
        "VM_OBJ_PTR_WIRE_SIZE": vm_obj_ptr_wire,
        "VM_RETAIN_HDR_LEN": extract_int_define("components/vm/vm_core/retain/vm_retain.c", "RETAIN_HDR_LEN"),
        "VM_RETAIN_REC_FIXED": extract_int_define("components/vm/vm_core/retain/vm_retain.c", "RETAIN_REC_FIXED"),
        "VM_SUB_MAX_DEPTH": extract_int_define("components/vm/vm_core/sub/vm_sub.c", "SUB_MAX_DEPTH"),
        "VM_TEXT_DECIMALS_MAX": extract_enum_value("components/vm/vm_core/obj/vm_text.h", "VM_TEXT_DECIMALS_MAX"),
        "VM_TEXT_SLOT_MARK": extract_enum_value("components/vm/vm_core/obj/vm_text.h", "VM_TEXT_SLOT_MARK"),
        "VM_WIRE_HEAD_NAME_SHIFT": extract_int_define("components/vm/vm_core/loader/vm_wire.h", "VM_WIRE_HEAD_NAME_SHIFT"),
        "VM_WIRE_HEAD_TYPE_MASK": extract_int_define("components/vm/vm_core/loader/vm_wire.h", "VM_WIRE_HEAD_TYPE_MASK"),
    }

    structs = {
        "cmd_addressed_body_hdr": {
            "size": 4,
            "packed": True,
            "source_file": "components/core/cmd/cmd.h",
            "fields": [
                {"name": "dir", "type": "u8", "offset": 0, "size": 1},
                {"name": "target", "type": "u8", "offset": 1, "size": 1},
                {"name": "op", "type": "u16", "offset": 2, "size": 2},
            ],
        },
        "cmd_addressed_frame_hdr": {
            "size": 5,
            "packed": True,
            "source_file": "components/core/cmd/cmd.h",
            "fields": [
                {"name": "key", "type": "u8", "offset": 0, "size": 1},
                {"name": "dir", "type": "u8", "offset": 1, "size": 1},
                {"name": "target", "type": "u8", "offset": 2, "size": 1},
                {"name": "op", "type": "u16", "offset": 3, "size": 2},
            ],
        },
        "cmd_hdr_t": parse_struct("cmd_hdr_t"),
        "cmd_service_body_hdr": {
            "size": 2,
            "packed": True,
            "source_file": "components/core/cmd/cmd.h",
            "fields": [
                {"name": "dir", "type": "u8", "offset": 0, "size": 1},
                {"name": "op", "type": "u8", "offset": 1, "size": 1},
            ],
        },
        "cmd_service_frame_hdr": {
            "size": 3,
            "packed": True,
            "source_file": "components/core/cmd/cmd.h",
            "fields": [
                {"name": "key", "type": "u8", "offset": 0, "size": 1},
                {"name": "dir", "type": "u8", "offset": 1, "size": 1},
                {"name": "op", "type": "u8", "offset": 2, "size": 1},
            ],
        },
        "err_record_cmd_t": parse_struct("err_record_cmd_t"),
        "err_record_node_hdr": {
            "size": 5,
            "packed": True,
            "source_file": "components/core/errors/err_record.h",
            "fields": [
                {"name": "tag", "type": "u32", "offset": 0, "size": 4},
                {"name": "len", "type": "u8", "offset": 4, "size": 1},
            ],
        },
        "sys_ble_list_chr_hdr": {
            "size": 5,
            "packed": True,
            "source_file": "components/sys/wireless/sys_ble/sys_ble.c",
            "fields": [
                {"name": "uuid", "type": "u16", "offset": 0, "size": 2},
                {"name": "flags", "type": "u8", "offset": 2, "size": 1},
                {"name": "tx_size", "type": "u16", "offset": 3, "size": 2},
            ],
        },
        "sys_ble_list_svc_hdr": {
            "size": 4,
            "packed": True,
            "source_file": "components/sys/wireless/sys_ble/sys_ble.c",
            "fields": [
                {"name": "uuid", "type": "u16", "offset": 0, "size": 2},
                {"name": "flags", "type": "u8", "offset": 2, "size": 1},
                {"name": "count", "type": "u8", "offset": 3, "size": 1},
            ],
        },
        "sys_ble_scan_hdr": {
            "size": 2,
            "packed": True,
            "source_file": "components/sys/wireless/sys_ble/sys_ble_central.c",
            "fields": [
                {"name": "scanning", "type": "u8", "offset": 0, "size": 1},
                {"name": "count", "type": "u8", "offset": 1, "size": 1},
            ],
        },
        "sys_ble_scan_row_t": extract_ble_scan_row(),
        "sys_io_pin_t": parse_struct("sys_io_pin_t"),
        "sys_session_hello_t": parse_struct("sys_session_hello_t"),
        "sys_watch_entry_hdr": {
            "size": 3,
            "packed": True,
            "source_file": "components/sys/sys_watch/sys_watch.c",
            "fields": [
                {"name": "owner", "type": "u8", "offset": 0, "size": 1},
                {"name": "id", "type": "u8", "offset": 1, "size": 1},
                {"name": "status", "type": "u8", "offset": 2, "size": 1},
            ],
        },
        "vm_accessor_t": {
            "size": extract_static_assert_size("components/vm/vm_core/obj/vm_obj_access_core.h", "vm_accessor_t"),
            "packed": False,
            "source_file": "components/vm/vm_core/obj/vm_obj_access_core.h",
        },
        "vm_block_data_t": {
            "size": extract_static_assert_size("components/vm/vm_core/block/vm_block.h", "vm_block_data_t"),
            "packed": False,
            "source_file": "components/vm/vm_core/block/vm_block.h",
        },
        "vm_block_device_data_t": parse_struct("vm_block_device_data_t"),
        "vm_dev_op_t": parse_struct("vm_dev_op_t"),
        "vm_expr_code_t": parse_struct("vm_expr_code_t"),
        "vm_index_t": {
            "size": extract_static_assert_size("components/vm/vm_core/obj/vm_obj_access_core.h", "vm_index_t"),
            "packed": False,
            "source_file": "components/vm/vm_core/obj/vm_obj_access_core.h",
        },
        "vm_sub_frame_hdr": {
            "size": extract_int_define("components/vm/vm_core/sub/vm_sub.c", "SUB_FRAME_HDR_LEN"),
            "packed": True,
            "source_file": "components/vm/vm_core/sub/vm_sub.c",
            "fields": [
                {"name": "op", "type": "u8", "offset": 0, "size": 1},
                {"name": "count", "type": "u8", "offset": 1, "size": 1},
            ],
        },
        "vm_wire_acc_t": parse_struct("vm_wire_acc_t"),
        "vm_wire_block_t": parse_struct("vm_wire_block_t"),
        "vm_wire_data_t": parse_struct("vm_wire_data_t"),
        "vm_wire_idx_literal_t": parse_struct("vm_wire_idx_literal_t"),
        "vm_wire_idx_name_t": parse_struct("vm_wire_idx_name_t"),
        "vm_wire_idx_ref_t": parse_struct("vm_wire_idx_ref_t"),
        "vm_wire_obj_t": parse_struct("vm_wire_obj_t"),
        "vm_wire_open_t": parse_struct("vm_wire_open_t"),
        "vm_wire_patch_t": parse_struct("vm_wire_patch_t"),
        "vm_wire_sub_t": parse_struct("vm_wire_sub_t"),
    }

    # Cross-check parsed struct sizes against _Static_asserts in the same C file.
    for name, sdef in structs.items():
        asserted = extract_static_assert_size(sdef["source_file"], name)
        if asserted is not None and sdef["size"] != asserted:
            fail(f"generate_firmware.py: parsed size of {name} ({sdef['size']}) != _Static_assert ({asserted})")

    tables = {
        "vm_expr_ops": {
            "bit": extract_expr_op_table("components/vm/vm_blocks/core/expr_core/vm_expr_core.h", "vm_bit_ops", "VM_BIT_"),
            "float": extract_expr_op_table("components/vm/vm_blocks/core/expr_core/vm_expr_core.h", "vm_expr_ops", "VM_EXPR_"),
        },
        "vm_obj_widths": extract_vm_obj_widths(vm_obj_ptr_wire),
        "vm_text_format": extract_text_formats(),
    }

    return {
        "$schema": schema_ref(OUT, "firmware.schema.json"),
        "schemaVersion": SCHEMA_VERSION,
        "kind": "firmware",
        "constants": dict(sorted(constants.items())),
        "structs": dict(sorted(structs.items())),
        "tables": tables,
        "lvgl": extract_lvgl(),
    }


def main():
    publish(OUT, build_firmware(), "generate_firmware.py")


if __name__ == "__main__":
    main()
