"""Publishes the error catalog of the firmware as one JSON: components/core/errors/errors.json (kept in git).

Reads MODULE_ID_DECLARE, the ERR_MODULE_DEFINE(MODULE_ID_<NAME>, MAP) and the ERR_*_MAP(X, M) macros from the headers
and sources under components/. The text a user reads comes from the module's `errors_<module>.json` next to the header of
its map (schemas/error-texts.schema.json): a message template per error and what a field refers to where the field's
name does not say it. Enum groups named there are the ones generate_enums.py publishes.
The names of the esp_err_t codes (`esp_errs`) are ESP-IDF's own table, components/esp_common/src/esp_err_to_name.c of the
ESP-IDF the firmware builds with: IDF_PATH, else the `idf_path` of a firmware build (build/ or build_esp32/,
project_description.json).
The reasons a Wi-Fi station loses its network (`wifi_reasons`, the last error of sys_wifi's STATUS) are ESP-IDF's
wifi_err_reason_t, components/esp_wifi/include/esp_wifi_types_generic.h of the same ESP-IDF.

Output: components/core/errors/errors.json (generated: do not edit), checked by schemas/errors.schema.json

Usage: python tools/descriptors/generate_errors.py [--check]
"""
import os
import re
from functools import lru_cache
from pathlib import Path

from _common import COMPONENTS_DIR, ROOT, fail, load_json, publish, read, rel, schema_ref, sources

OUT = COMPONENTS_DIR / "core" / "errors" / "errors.json"
SCHEMA_VERSION = 4
PAYLOAD_MAX = 64

SEVERITIES = {"ERR_SEV_NONE": 0, "ERR_SEV_LOW": 1, "ERR_SEV_MEDIUM": 2, "ERR_SEV_HIGH": 3, "ERR_SEV_CRITICAL": 4}

TYPES = {
    "uint8_t": ("u8", 1),
    "int8_t": ("i8", 1),
    "uint16_t": ("u16", 2),
    "int16_t": ("i16", 2),
    "uint32_t": ("u32", 4),
    "int32_t": ("i32", 4),
    "uint64_t": ("u64", 8),
    "int64_t": ("i64", 8),
    "esp_err_t": ("i32", 4),
    "float": ("f32", 4),
    "bool": ("u8", 1),
}

# What an id field refers to (`id_kind`), published as `id_kinds`. A kind with a `scope` is numbered within an instance of
# that kind (a pin of a device): the field's `of` names the field that holds it, else the app takes the nearest one in the
# chain. `format: hex`: the number is shown in hex. `set_of`: the field is a bit set, bit i the instance i of that kind.
ID_KIND_INFO = {
    "device": {"alias": "Device", "description": "A device by its ID"},
    "device_type": {"alias": "Device type", "description": "A device type (type_id of a device descriptor)"},
    "device_op": {"alias": "Device command", "description": "A device command: contract << 8 | op", "format": "hex", "scope": "device"},
    "pin": {"alias": "Pin", "description": "A pin of a device", "scope": "device"},
    "channel": {"alias": "Channel", "description": "A channel of a device", "scope": "device"},
    "i2c_address": {"alias": "I2C address", "description": "A 7-bit address on an I2C bus", "format": "hex", "scope": "device"},
    "vm_object": {"alias": "Variable", "description": "A VM object by its id: a variable of the program or one of its elements"},
    "vm_accessor": {"alias": "Accessor", "description": "A VM accessor by its id: the path a block reads or writes through"},
    "vm_block": {"alias": "Block", "description": "A VM block by its place in the execution order"},
    "vm_block_input": {"alias": "Block input", "description": "An input pin of a VM block, from 0", "scope": "vm_block"},
    "vm_block_output": {"alias": "Block output", "description": "An output pin of a VM block, from 0", "scope": "vm_block"},
    "vm_block_enable": {"alias": "Block enable", "description": "An enable source of a VM block, from 0", "scope": "vm_block"},
    "vm_block_type": {"alias": "Block type", "description": "A VM block type (wire_id of a block descriptor)"},
    "vm_op": {"alias": "Program command", "description": "A command of the VM router"},
    "action": {"alias": "Action", "description": "A stored action by its ID"},
    "project_section": {"alias": "Project section", "description": "A section of the stored project by its ID"},
    "router_key": {"alias": "Command target", "description": "A router key"},
    "router_op": {"alias": "Command", "description": "A command of a router by its op code", "format": "hex", "scope": "router_key"},
    "peer": {"alias": "Sender", "description": "Who sent a command (cmd_src): a board, a client or this board"},
    "board": {"alias": "Board", "description": "A board by its id among the wired boards"},
    "port": {"alias": "Connection", "description": "A data matrix port: its kind in the high byte, a module's number or a provider's id in the low one", "format": "hex"},
    "event": {"alias": "Event", "description": "An event tag: its contract's id in the upper 16 bits, its code in the lower", "format": "hex"},
    "device_set": {"alias": "Devices", "description": "A set of devices: bit i is device i", "set_of": "device"},
    "link": {"alias": "Link", "description": "A router link (a transport connection)"},
    "transport": {"alias": "Transport", "description": "A transport provider"},
    "ble_uuid": {"alias": "UUID", "description": "A 16-bit BLE UUID", "format": "hex"},
    "stream": {"alias": "Stream", "description": "A data stream by its id (the first byte of its frames)"},
    "contract": {"alias": "Contract", "description": "A device contract by its ID"},
    "error_tag": {"alias": "Error", "description": "An error tag"},
    "esp_err": {"alias": "ESP-IDF error", "description": "An esp_err_t code", "format": "hex"},
}

# field name -> id kind, for every module, then per module (what the number means to the app); errors_<module>.json and
# `/* @id kind */` notes override them
ID_KINDS = {"pin": "pin", "source_pin": "pin", "provider": "transport", "stream": "stream", "contract": "contract", "tag": "error_tag"}
MODULE_ID_KINDS = {
    "MODULE_ID_I2C": {"bus": "device", "addr": "i2c_address"},
    "MODULE_ID_UART": {"port": "device", "owner": "device"},
    "MODULE_ID_SYS_DEVICE": {"id": "device", "user": "device", "owner": "device", "dep": "device", "type": "device_type", "op": "device_op", "users": "device_set", "board": "board"},
    "MODULE_ID_IO": {"id": "device"},
    "MODULE_ID_SYS_POWER": {"id": "device", "channel": "channel"},
    "MODULE_ID_DISPLAY": {"id": "device"},
    "MODULE_ID_SPI": {"bus": "device", "owner": "device"},
    "MODULE_ID_RENDER": {"id": "device"},
    "MODULE_ID_TOUCH": {"id": "device"},
    "MODULE_ID_PWRM": {"id": "device", "source": "device", "channel": "channel"},
    "MODULE_ID_SYS_EVENT": {"source": "device", "device": "device", "channel": "channel", "event": "event"},
    "MODULE_ID_ROUTER": {"key": "router_key", "link": "link", "code": "router_op"},
    "MODULE_ID_ROUTER_QUEUE": {"src": "peer", "port": "port", "board": "board"},
    "MODULE_ID_WATCH": {"board": "board"},
    "MODULE_ID_SESSION": {"dst": "board"},
    "MODULE_ID_REMOTE": {"board": "board"},
    "MODULE_ID_ACTIONS": {"id": "action"},
    "MODULE_ID_PROJECT": {"id": "project_section"},
    "MODULE_ID_BLE": {"uuid": "ble_uuid"},
    "MODULE_ID_VM": {"obj_id": "vm_object", "parent_id": "vm_object", "acc_id": "vm_accessor", "block_idx": "vm_block", "blk_id": "vm_block", "packet": "vm_op", "device_id": "device"},
}
UNITS = {"_Hz": "Hz", "_mV": "mV", "_mA": "mA", "_ms": "ms", "_us": "us"}  # field name suffix -> unit

MODULE_DECLARE_RE = re.compile(r"^\s*MODULE_ID_DECLARE\(\s*(MODULE_ID_\w+)\s*,\s*(0x[0-9a-fA-F]+|\d+)u?\s*\)", re.MULTILINE)
MODULE_DEFINE_RE = re.compile(r"^ERR_MODULE_DEFINE\(\s*(MODULE_ID_\w+)\s*,\s*(\w+)\s*\)", re.MULTILINE)
MAP_RE = re.compile(r"^#define\s+(\w+_MAP)\(X,\s*M\)((?:[^\n]*\\\n)*[^\n]*)", re.MULTILINE)
CORE_IDS = {"MODULE_ID_CORE": 0}  # errors.h: the core errors are no module
FIELD_RE = re.compile(r"(?P<type>[\w ]+?)\s+(?P<name>\w+)(?:\[(?P<count>\d+)\])?")
NOTE_RE = re.compile(r"/\*\s*@([a-z-]+)\s+([\w-]+)\s*\*/")


def balanced(text, start):
    """(the text inside the parentheses opened at `start`, the index after the closing one)."""
    depth = 0
    for i in range(start, len(text)):
        depth += (text[i] == "(") - (text[i] == ")")
        if depth == 0:
            return text[start + 1:i], i + 1
    fail("unbalanced parenthesis in error map")


def split_top(text):
    """Splits at the commas that are outside parentheses and braces."""
    parts, depth, current = [], 0, ""
    for ch in text:
        depth += (ch in "({") - (ch in ")}")
        if ch == "," and depth == 0:
            parts.append(current.strip())
            current = ""
        else:
            current += ch
    return parts + [current.strip()]


def id_kind(name, ctype, module, tag):
    if name in MODULE_ID_KINDS.get(module, {}):
        return MODULE_ID_KINDS[module][name]
    if name in ID_KINDS:
        return ID_KINDS[name]
    if ctype == "esp_err_t" or (name == "code" and "ESP" in tag):
        return "esp_err"
    return None


def parse_fields(body, context, module, tag):
    """([field], payload size) of a map entry's `{ type name; ... }`; `/* @id kind */` and `/* @enum-ref name */` annotate a field."""
    fields, offset = [], 0
    for piece in body.strip().strip("{}").split(";"):
        lead = re.match(r"(?:\s*/\*.*?\*/)*", piece, flags=re.DOTALL)[0]
        decl = piece[len(lead):].strip()

        # an annotation after a field belongs to it; before the first field it belongs to the next declaration
        notes = {"id": None, "enum-ref": None}
        for key, value in NOTE_RE.findall(lead):
            if key not in notes:
                continue
            if fields:
                fields[-1]["id_kind" if key == "id" else "enum_ref"] = value.replace("-", "_") if key == "id" else value
            else:
                notes[key] = value.replace("-", "_") if key == "id" else value
        if not decl:
            continue

        match = FIELD_RE.fullmatch(decl)
        if not match:
            fail(f"{context}: cannot parse field declaration '{decl}'")
        ctype, name, count = match["type"].strip(), match["name"], match["count"]
        if ctype == "char" and count:
            wire, size = "chars", int(count)
        elif ctype in TYPES and not count:
            wire, size = TYPES[ctype]
        else:
            fail(f"{context}: field '{decl}' has unsupported type '{ctype}'")

        field = {"name": name, "type": wire, "offset": offset, "size": size}
        kind = notes["id"] or id_kind(name, ctype, module, tag)
        if kind:
            field["id_kind"] = kind
        if notes["enum-ref"]:
            field["enum_ref"] = notes["enum-ref"]
        unit = next((u for suffix, u in UNITS.items() if name.endswith(suffix)), None)
        if unit:
            field["unit"] = unit
        fields.append(field)
        offset += size

    if offset > PAYLOAD_MAX:
        fail(f"{context}: payload of {offset} bytes exceeds limit of {PAYLOAD_MAX}")
    return fields, offset


def parse_map(body, symbol, module_id, map_name):
    """The tags of one ERR_*_MAP: `X(M, NAME, code, severity, { payload })` with an optional `/* description */`."""
    tags, seen, position = [], {}, 0
    while True:
        found = re.search(r"\bX\(", body[position:])
        if not found:
            return sorted(tags, key=lambda t: t["code"])
        call, position = balanced(body, position + found.start() + 1)
        tail = re.match(r"\s*/\*(?!@)(.*?)\*/", body[position:], flags=re.DOTALL)
        parts = split_top(call)
        if len(parts) < 5 or parts[0] != "M":
            fail(f"{map_name}: entry is not X(M, NAME, code, severity, {{ payload }})")
        name, code_text, severity = parts[1:4]
        if not re.fullmatch(r"\d+", code_text) or not 1 <= int(code_text) <= 0xFFFF:
            fail(f"{name}: code '{code_text}' is not a number 1..65535")
        if severity not in SEVERITIES:
            fail(f"{name}: unknown severity {severity}")
        code = int(code_text)
        if code in seen:
            fail(f"{name}: code {code} already used by {seen[code]}")
        seen[code] = name

        fields, size = parse_fields(", ".join(parts[4:]), name, symbol, name)
        entry = {"code": code, "tag": (module_id << 16) | code, "name": name, "severity": SEVERITIES[severity], "size": size, "fields": fields}
        if tail and tail[1].strip():
            entry["description"] = " ".join(tail[1].split())
        if SEVERITIES[severity] == SEVERITIES["ERR_SEV_NONE"]:
            entry["context"] = True
        tags.append(entry)


PLACEHOLDER_RE = re.compile(r"\{([^{}]*)\}")


@lru_cache(maxsize=None)
def enums():
    from generate_enums import scan as scan_enums
    return scan_enums()[0]


def apply_texts(module, tags, path):
    """Merges errors_<module>.json (the message templates, and what fields refer to) into the module's tags."""
    if not path.exists():
        fail(f"{module['symbol']}: {rel(path)} is missing (a message template for every error)")
    doc = load_json(path)
    where = rel(path)
    if doc.get("module") != module["symbol"]:
        fail(f"{where}: module is {doc.get('module')}, the map is {module['symbol']}")
    texts = doc.get("errors", {})
    by_name = {t["name"]: t for t in tags}
    for name in texts:
        if name not in by_name:
            fail(f"{where}: {name} is not an error of {module['symbol']}")
    for tag in tags:
        text = texts.get(tag["name"])
        if not text or not text.get("message", "").strip():
            fail(f"{where}: {tag['name']} has no message")
        fields = {f["name"]: f for f in tag["fields"]}
        for name, override in text.get("fields", {}).items():
            field = fields.get(name)
            if not field:
                fail(f"{where}: {tag['name']} has no field {name}")
            for key in ("id_kind", "of", "enum_ref", "unit", "format"):
                if key in override:
                    field[key] = override[key]
            if override.get("id_kind") is None and "id_kind" in override:
                del field["id_kind"]
            if "id_kind_by" in override:
                by = override["id_kind_by"]
                field.pop("id_kind", None)
                selector = fields.get(by["field"])
                if not selector:
                    fail(f"{where}: {tag['name']}.{name}: id_kind_by names {by['field']}, which is not a field")
                group = selector.get("enum_ref")
                # by member name of the selector's enum group, or by number when it has none (a flag)
                members = {m["name"]: m["value"] for m in enums().get(group, {}).get("members", [])} if group else {}
                kinds = {}
                for member, kind in by["kinds"].items():
                    if not group and member.isdigit():
                        members[member] = int(member)
                    if member not in members:
                        fail(f"{where}: {tag['name']}.{name}: {member} is not " + (f"a member of {group}" if group else "a number (the selector has no enum_ref)"))
                    if kind not in ID_KIND_INFO:
                        fail(f"{where}: {tag['name']}.{name}: unknown id kind {kind}")
                    kinds[str(members[member])] = kind
                field["id_kind_by"] = {"field": by["field"], "kinds": kinds}
        for field in tag["fields"]:
            kind = field.get("id_kind")
            if kind and kind not in ID_KIND_INFO:
                fail(f"{where}: {tag['name']}.{field['name']}: unknown id kind {kind}")
            if field.get("enum_ref") and field["enum_ref"] not in enums():
                fail(f"{where}: {tag['name']}.{field['name']}: enum group {field['enum_ref']} is not published")
            scope = ID_KIND_INFO.get(kind, {}).get("scope")
            if "of" in field:
                holder = fields.get(field["of"])
                if not holder or holder.get("id_kind") != scope:
                    fail(f"{where}: {tag['name']}.{field['name']}: of = {field['of']} is not a {scope} field of the error")
            elif scope:
                holders = [f["name"] for f in tag["fields"] if f.get("id_kind") == scope]
                if len(holders) > 1:
                    fail(f"{where}: {tag['name']}.{field['name']}: a {kind} of which {scope} ({', '.join(holders)})? Set `of`")
                if holders:
                    field["of"] = holders[0]
        message = " ".join(text["message"].split())
        for placeholder in PLACEHOLDER_RE.findall(message):
            if placeholder not in fields:
                fail(f"{where}: {tag['name']}: message names {{{placeholder}}}, which is not a field ({', '.join(fields) or 'none'})")
        tag["message"] = message
        if tag["severity"] != SEVERITIES["ERR_SEV_NONE"] and not text.get("hint", "").strip():
            fail(f"{where}: {tag['name']} has no hint (what the user can do about it; every error but a context one has one)")
        if text.get("hint", "").strip():
            hint = " ".join(text["hint"].split())
            for placeholder in PLACEHOLDER_RE.findall(hint):
                if placeholder not in fields:
                    fail(f"{where}: {tag['name']}: hint names {{{placeholder}}}, which is not a field ({', '.join(fields) or 'none'})")
            tag["hint"] = hint


def texts_file(symbol, folder):
    """The errors_<module>.json next to a map whose `module` is the map's module."""
    found = [p for p in sorted(folder.glob("errors_*.json")) if load_json(p).get("module") == symbol]
    if len(found) != 1:
        fail(f"{symbol}: {len(found)} errors_*.json in {rel(folder)} name it as their module, expected 1")
    return found[0]


def scan():
    ids, names, maps, map_file = dict(CORE_IDS), {}, {}, {}
    for path in sources(".h", ".c"):
        text = read(path)
        for m in MODULE_DECLARE_RE.finditer(text):
            ids[m[1]] = int(m[2], 0)
        for m in MODULE_DEFINE_RE.finditer(text):
            if m[1] in names:
                fail(f"{rel(path)}: duplicate ERR_MODULE_DEFINE for {m[1]}")
            names[m[1]] = m[2]
        for m in MAP_RE.finditer(text):
            maps[m[1]] = m[2].replace("\\\n", " ")
            map_file[m[1]] = path

    modules = []
    for symbol, map_name in sorted(names.items(), key=lambda item: ids.get(item[0], 1 << 16)):
        if symbol not in ids:
            fail(f"{symbol} has no MODULE_ID_DECLARE")
        if map_name not in maps:
            fail(f"{symbol}: map {map_name} not found in headers")
        texts = texts_file(symbol, map_file[map_name].parent)
        module = {
            "id": ids[symbol],
            "name": symbol[len("MODULE_ID_"):],
            "symbol": symbol,
            "source_file": rel(map_file[map_name]),
            "texts_file": rel(texts),
            "tags": parse_map(maps[map_name], symbol, ids[symbol], map_name),
        }
        apply_texts(module, module["tags"], texts)
        modules.append(module)
    known = {m["texts_file"] for m in modules}
    for path in sources(".json"):
        if path.name.startswith("errors_") and rel(path) not in known:
            fail(f"{rel(path)}: no error module has its map next to it under that name")
    return modules


ESP_ERR_RE = re.compile(r"ERR_TBL_IT\((\w+)\),\s*/\*\s*(-?\d+)(?:\s+0x[0-9a-fA-F]+)?\s*(.*?)\s*\*/")


def idf_file(*parts):
    """A file of the ESP-IDF the firmware builds with: IDF_PATH, else the firmware build's idf_path."""
    candidates = [os.environ.get("IDF_PATH")]
    for build in ("build", "build_esp32"):
        description = ROOT / build / "project_description.json"
        if description.exists():
            candidates.append(load_json(description).get("idf_path"))
    for idf in filter(None, candidates):
        if Path(idf).joinpath(*parts).exists():
            return Path(idf).joinpath(*parts)
    fail("ESP-IDF not found: set IDF_PATH (or build the firmware once with tools/idf.sh or tools/idf.ps1); "
         f"the names of its codes come from {'/'.join(parts)}")


def esp_errs():
    """[{value, name, description}] of ESP-IDF's esp_err_to_name table, by value; a value named twice keeps its first name."""
    table = idf_file("components", "esp_common", "src", "esp_err_to_name.c")
    if not table.exists():
        fail(f"{table} is missing: the names of the esp_err_t codes come from it")
    named = {}
    for name, value, description in ESP_ERR_RE.findall(read(table)):
        named.setdefault(int(value), {"value": int(value), "name": name, **({"description": description} if description else {})})
    if not named:
        fail(f"{table}: no ERR_TBL_IT entries")
    return [named[v] for v in sorted(named)]


WIFI_REASON_RE = re.compile(r"(WIFI_REASON_\w+)\s*=\s*(\d+)\s*,\s*/\*\*<\s*(.*?)\s*\*/")


def wifi_reasons():
    """[{value, name, description}] of ESP-IDF's wifi_err_reason_t, by value; a value named twice keeps its first name."""
    header = idf_file("components", "esp_wifi", "include", "esp_wifi_types_generic.h")
    if not header.exists():
        fail(f"{header} is missing: the reasons a Wi-Fi station loses its network come from it")
    named = {}
    for name, value, description in WIFI_REASON_RE.findall(read(header)):
        named.setdefault(int(value), {"value": int(value), "name": name, **({"description": description} if description else {})})
    if not named:
        fail(f"{header}: no WIFI_REASON_ entries")
    return [named[v] for v in sorted(named)]


def main():
    publish(OUT, {
        "$schema": schema_ref(OUT, "errors.schema.json"),
        "schemaVersion": SCHEMA_VERSION,
        "kind": "errors",
        "severities": SEVERITIES,
        "id_kinds": ID_KIND_INFO,
        "esp_errs": esp_errs(),
        "wifi_reasons": wifi_reasons(),
        "modules": scan(),
    }, "generate_errors.py")


if __name__ == "__main__":
    main()
