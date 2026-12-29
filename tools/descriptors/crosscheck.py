"""Checks the references between descriptors, and of a command to its op in C, which no single schema can see.

  device     "contracts" name existing contracts
  provider   "type" is a member of sys_data_provider_type_e, and no two providers have it
  returns    a `lead` leads rows: `array` is true
  command    one with a read and a write side is a mirror: read.returns has the fields of write.args (id, raw_type, size)
             its C symbol is a row of an op table (P_OPERATIONS), with the same number, module and sides; its payloads have
             the size of the row's C types, and their fields the name, offset and type of a C field
             every row of a table that is not SYS_DEVICE_OP_LOCAL has a command
  device     "type" is what its driver declares, "config" has the fields of its C struct
  device     "lacks" names what its driver does not do of its contracts: the ops that are not in its op table, and the events its
             code does not name; "unwired" entries are ops of a driver with a has_op
  device     a contract with a `channel` field needs the device's provides.channels (or provides.pins)
  field      a `control` fits its field: slider = a number with min, max and a default, switch = a choice of two options
  vm-block   no two block types have one number
             device.contract / device.device_type name an existing contract / device
             variant "op" is a command of that contract, "dir" one of its sides (needed when it has both); "args" keys are
             arguments of that side
             the "idle" options of a device block are 0 or the op code of a command with a write side: (contract_id << 8) | op,
             or 0xFF00 | op for a device's own command
             "fixed" / "default" / condition values fit the enum group, the options or the contract choice they refer to
             "{name}" in a header or body is a field, an argument, a pin, "device" or "variant"
             conditions name a field of the block, "device.<config id>" of the device, or a variant of the block
  sim-device "id" is a device type, and its file is named after it; no control is in two groups

Blocks without a descriptor are listed, not failed: descriptors are written one block at a time.

Usage: python tools/descriptors/crosscheck.py
"""
import re

from _blocks import DEVICE_OP_BLOCK, block_numbers
from _common import fail, load_json, rel, sim_sources, sources
from _ops import device_types, entries, op_code, ops, sides, table_modules
from _structs import C_SCALARS, code, struct
from generate_enums import scan as scan_enums

PLACEHOLDER = re.compile(r"\{([^{}]+)\}")


def load(prefix):
    """{id: (path, document)} of every descriptor file whose name starts with `prefix`."""
    found = {}
    for path in sources(".json"):
        if path.name.startswith(prefix):
            document = load_json(path)
            found[document["id"]] = (path, document)
    return found


def spots(sdef, base=0):
    """Where a field may be in a struct: (offset, size, name, wire type) of its fields, those of a struct in it and the
    elements of an array. An element has no name, only a scalar has a wire type."""
    for m in sdef.members:
        at = base + m.offset
        wire = C_SCALARS[m.ctype][0] if m.struct is None else None
        yield at, m.size, m.name, wire if m.count is None else None
        for i in range(1 if m.count is None else m.count):
            if m.count is not None:
                yield at + i * m.width, m.width, None, wire
            if m.struct is not None:
                yield from spots(m.struct, at + i * m.width)


def pin_ids(pins):
    return {p["id"] for p in pins if "id" in p}


class Checker:
    def __init__(self):
        self.problems = []
        self.contracts = load("contract_")
        self.devices = load("device_")
        self.providers = load("provider_")
        self.enums = scan_enums()[0]

    def error(self, path, where, message):
        self.problems.append(f"{rel(path)}: {where}: {message}")

    def enum_values(self, name):
        return {m["value"] for m in self.enums.get(name, {}).get("members", [])}

    def allowed(self, field):
        """The values a contract argument / config field can take, or None when anything goes."""
        if field.get("type") == "enum" and "enum" in field:
            return self.enum_values(field["enum"])
        if "options" in field:
            return {o["value"] for o in field["options"]}
        return None

    def devices_check(self):
        for path, document in self.devices.values():
            for name in document.get("contracts", []):
                if name not in self.contracts:
                    self.error(path, "contracts", f"'{name}' is not a contract (no contract_*.json with that id)")

    def providers_check(self):
        types = {m["name"] for m in self.enums.get("sys_data_provider_type_e", {}).get("members", [])}
        seen = {}
        for path, document in self.providers.values():
            kind = document.get("type")
            if kind not in types:
                self.error(path, "type", f"'{kind}' is not a member of sys_data_provider_type_e")
            elif kind in seen:
                self.error(path, "type", f"'{kind}' is also {rel(seen[kind])}'s")
            seen[kind] = path

    def leads_check(self):
        for path, document in list(self.contracts.values()) + list(self.devices.values()):
            for c in document.get("commands", []):
                for side in ("read", "write"):
                    returns = (c.get(side) or {}).get("returns") or {}
                    if "lead" in returns and returns.get("array") is not True:
                        self.error(path, f"commands/{c['id']}/{side}/returns", "a `lead` leads rows: `array` must be true")

    def mirrors_check(self):
        def shape(part):
            return [(f.get("id"), f.get("raw_type"), f.get("size")) for f in (part or {}).get("fields", [])]
        for path, document in list(self.contracts.values()) + list(self.devices.values()):
            for c in document.get("commands", []):
                if "read" in c and "write" in c and shape(c["read"].get("returns")) != shape(c["write"].get("args")):
                    self.error(path, f"commands/{c['id']}", "a command with both sides is a mirror: read.returns must have the fields of write.args")

    def ops_check(self):
        """A command is its op in C: the table's row and the handlers registered for it."""
        modules = {m["name"]: m["value"] for m in self.enums["module_id"]["members"]}
        described = set()
        for path, document in list(self.contracts.values()) + list(self.devices.values()):
            module = document.get("contract_id", document.get("router_key"))
            for command in document.get("commands", []):
                symbol, where = command["symbol"], f"commands/{command['id']}"
                described.add(symbol)
                op = ops().get(symbol)
                if op is None:
                    code = op_code(symbol, modules)
                    if code is None:
                        near = [s for s in ops() if s.endswith("_" + symbol) or symbol.endswith("_" + s)][:1]
                        described.update(near)  # told once, here
                        self.error(path, f"{where}/symbol", f"'{symbol}' is no op in C" + "".join(f" ({s}?)" for s in near))
                    elif code != (module << 8 | command["op"]):
                        self.error(path, f"{where}/op", f"{command['op']} of module {module}, but {symbol} is {code:#06x}")
                    continue
                if command["op"] != op.number:
                    self.error(path, f"{where}/op", f"{command['op']}, but {symbol} is {op.number} ({op.path})")
                owner = table_modules().get(op.table)
                if owner is not None and modules[owner] != module:
                    self.error(path, where, f"of module {module}, but {symbol} is of {owner} ({modules[owner]})")
                has = {side for side in ("read", "write") if side in command}
                for side in sorted(has ^ sides().get(symbol, set())):
                    self.error(path, f"{where}/{side}", f"no handler of {symbol} is registered for it" if side in has
                               else f"missing: {symbol} has a handler for it")
                for side, part, ctype in (("write", "args", op.value), ("read", "args", op.key), ("read", "returns", op.value)):
                    if side in command and not (part == "returns" and ctype == "cmd_none_t"):  # built by its handler
                        self.payload(path, f"{where}/{side}/{part}", command[side].get(part), ctype)
        for symbol, op in ops().items():
            if not op.local and symbol not in described:
                self.problems.append(f"{op.path}: {symbol}: no descriptor has this op")
        for path, document in self.devices.values():
            name, number = document["type"]["symbol"], document["type"]["id"]
            if device_types().get(name) != number:
                self.error(path, "type", f"{name} = {number}, but no driver declares it (SYS_DEVICE_TYPE_DECLARE)")
            config = document.get("config")
            if config and "struct" in config:
                self.payload(path, "config", config, config["struct"])

    def lacks_check(self):
        """What a device's `lacks` says against its driver: every .c and .h beside its descriptor."""
        text = {path: "\n".join(code(c) for c in sources(".c", ".h") if path.parent in c.parents) for path, _ in self.devices.values()}
        drivers = {}  # the ops some driver runs; one that none does is answered for them all (the locks of a pin)
        for source in text.values():
            for symbol, has in entries(source).items():
                drivers.setdefault(symbol, set()).update(has)
        for path, document in self.devices.values():
            own, has_op = entries(text[path]), "SYS_DEVICE_TYPE_DEFINE_HAS_OP" in text[path]
            said, wired = {}, set()
            for i, lack in enumerate(document.get("lacks", [])):
                at, name = f"lacks/{i}", lack["contract"]
                if name not in document.get("contracts", []) or name not in self.contracts:
                    self.error(path, at, f"'{name}' is not a contract of the device")
                    continue
                contract = self.contracts[name][1]
                commands = {c["id"]: c for c in contract.get("commands", [])}
                for text_id in lack.get("commands", []):
                    command, _, side = text_id.partition(":")
                    has = {s for s in ("read", "write") if s in commands.get(command, {})}
                    if not has or side and side not in has:
                        self.error(path, at, f"'{text_id}' is no command of {name}")
                        continue
                    for s in {side} if side else has:
                        if "unwired" not in lack:
                            said.setdefault(name, set()).add(f"{command}:{s}")
                        elif s not in own.get(commands[command]["symbol"], set()) or not has_op:
                            self.error(path, at, f"{command}:{s} does not follow the wiring: the driver has no has_op, or no such op")
                        else:
                            wired.add(command)
                for event in lack.get("events", []):
                    if event not in {e["id"] for e in contract.get("events", [])}:
                        self.error(path, at, f"'{event}' is no event of {name}")
                    said.setdefault(name, set()).add(event)
                if "unwired" in lack and lack["unwired"]["field"] not in {f["id"] for f in (document.get("config") or {}).get("fields", [])}:
                    self.error(path, at, f"'{lack['unwired']['field']}' is not a config field of the device")
            if has_op and not wired:
                self.error(path, "lacks", "the driver has a has_op: an `unwired` entry says which commands follow the wiring")
            for name in document.get("contracts", []):
                contract = self.contracts.get(name, (None, {}))[1]
                if "router_key" in contract:  # the lifecycle: sys_device runs it for every device
                    continue
                found = {f"{c['id']}:{s}" for c in contract.get("commands", []) for s in ("read", "write")
                         if s in c and s in drivers.get(c["symbol"], set()) - own.get(c["symbol"], set())}
                found |= {e["id"] for e in contract.get("events", []) if "symbol" in e and not re.search(rf"\b{e['symbol']}\b", text[path])}
                for thing in sorted(found - said.get(name, set())):
                    self.error(path, "lacks", f"{name} {thing}: the driver does not have it")
                for thing in sorted(said.get(name, set()) - found):
                    self.error(path, "lacks", f"{name} {thing}: the driver has it")

    def payload(self, path, where, part, ctype):
        """A payload of a command, or a device's config, against its C type. Bytes and lists have no fixed size."""
        part = part or {}
        fields = part.get("fields", [])
        if part.get("struct", ctype) != ctype:
            self.error(path, f"{where}/struct", f"'{part['struct']}', but the C type is {ctype}")
            return
        fixed = [f for f in fields if "size" in f and "offset" in f]
        whole = len(fixed) == len(fields) and not part.get("array") and part.get("type") != "bytes"
        if ctype in C_SCALARS:
            wire = C_SCALARS[ctype][0]
            kinds = [f["raw_type"] for f in fields] or [part.get("type")]
            if kinds != [wire]:
                self.error(path, where, f"{', '.join(map(str, kinds))}, but the C type is {ctype}")
            return
        sdef = struct(ctype)
        if sdef is None:
            self.error(path, where, f"no struct {ctype} in C")
            return
        size = sum(f["size"] for f in fixed)
        if whole and size != sdef.size:
            self.error(path, where, f"{size} bytes, but {ctype} is {sdef.size} ({sdef.path})")
        known = list(spots(sdef))
        for f in fixed:
            here = [s for s in known if s[:2] == (f["offset"], f["size"])]
            if not here:
                self.error(path, f"{where}/{f['id']}", f"{ctype} has no field of {f['size']} bytes at {f['offset']}")
            elif all(name not in (None, f["id"]) for _, _, name, _ in here):
                self.error(path, f"{where}/{f['id']}", f"the field at {f['offset']} of {ctype} is '{here[0][2]}'")
            elif all(wire not in (None, f["raw_type"]) for _, _, _, wire in here):
                self.error(path, f"{where}/{f['id']}", f"{f['raw_type']}, but {ctype}.{here[0][2]} is {here[0][3]}")

    def blocks(self):
        """Checks every block descriptor; returns (how many, block types without one)."""
        numbers, limit = block_numbers()
        if not numbers:
            return 0, []
        blocks = load("block_")
        for number in sorted(set(numbers.values())):
            names = sorted(n for n, v in numbers.items() if v == number)
            if len(names) > 1:
                self.problems.append(f"block number {number}: defined by {', '.join(names)}")
        for block_id, (path, block) in blocks.items():
            self.block(path, block)
        described = {f"VM_BLK_{b.upper()}" for b in blocks} | {DEVICE_OP_BLOCK}
        missing = sorted(n.removeprefix("VM_BLK_").lower() for n in numbers if n not in described and n != "VM_BLK_NONE")
        return len(blocks), missing

    def idle_address(self, path, block, device):
        """What the block does when it is disabled takes the first arguments its operations take: the board repeats those sent
        last (naddr of vm_block_device_op_data_t)."""
        def args(command, side="write"):
            found = command.get(side, {}).get("args", {})
            return [(a["id"], a.get("raw_type")) for a in (found if isinstance(found, list) else found.get("fields", []))]

        commands = device.get("commands", [])
        idle = [args(c) for f in block.get("fields", []) if f["id"] == "idle" for o in f.get("options", []) for c in commands
                if o["value"] & 0xFF == c["op"] and o["value"] != 0 and "write" in c]
        writes = [args(c) for v in block["variants"] for c in commands
                  if c["id"] == v.get("op") and "write" in c and v.get("dir") != "read"]
        for address in idle:
            if address != idle[0] or any(own[:len(address)] != address for own in writes):
                self.error(path, "fields/idle", "every operation for when it is disabled has to take the same first arguments as the block's operations, and no others")
                break

    def block(self, path, block):
        spec = block.get("device", {})
        contract = device = None
        if "contract" in spec:
            entry = self.contracts.get(spec["contract"])
            if entry is None:
                self.error(path, "device.contract", f"'{spec['contract']}' is not a contract")
            else:
                contract = entry[1]
        if "device_type" in spec:
            entry = self.devices.get(spec["device_type"])
            if entry is None:
                self.error(path, "device.device_type", f"'{spec['device_type']}' is not a device")
            else:
                device = entry[1]
        if contract is not None:  # the idle option of a contract block is 0 (hold) or the full op code: (contract_id << 8) | op
            codes = {0} | {(contract["contract_id"] << 8) | c["op"] for c in contract["commands"] if "write" in c}
            for field in block.get("fields", []):
                for option in field.get("options", []) if field["id"] == "idle" else []:
                    if option["value"] not in codes:
                        self.error(path, f"fields/idle/options/{option['alias']}", f"{option['value']} is not 0 or an op code of contract {contract['id']} ((contract_id << 8) | op)")
        if device is not None and contract is None:  # a device's own command is (SYS_DEVICE_CONTRACT_OWN << 8) | op
            own = next(
                (m["value"] for g in ("device_contract", "device_contract_own") for m in self.enums.get(g, {}).get("members", []) if m["name"] == "SYS_DEVICE_CONTRACT_OWN"),
                None,
            )
            if own is None:
                self.error(path, "device.device_type", "SYS_DEVICE_CONTRACT_OWN is not published in enums.json (device_contract_own)")
            else:
                codes = {0} | {(own << 8) | c["op"] for c in device.get("commands", []) if "write" in c}
                for field in block.get("fields", []):
                    for option in field.get("options", []) if field["id"] == "idle" else []:
                        if option["value"] not in codes:
                            self.error(path, f"fields/idle/options/{option['alias']}", f"{option['value']} is not 0 or an op code of a command of device {device['id']} ((0xFF << 8) | op)")
                if block["integration"] == "device":
                    self.idle_address(path, block, device)
        for field in block.get("fields", []):  # the app leaves out a setting that has no place, without a word
            if "raw_type" not in field or "offset" not in field:
                self.error(path, f"fields/{field['id']}", "has no 'raw_type' and 'offset': where the block's state keeps it")
        if "opcodes" in block:
            opcodes = block["opcodes"]
            if "editor" not in block:
                self.error(path, "opcodes", "'opcodes' needs an 'editor'")
            if opcodes["enum"] not in self.enums:
                self.error(path, "opcodes/enum", f"'{opcodes['enum']}' is not published (mark it with //#ref-enum)")
        configs = {f["id"]: f for f in (device or {}).get("config", {}).get("fields", [])}
        variant_ids = {v["id"] for v in block.get("variants", [])}

        for variant in block.get("variants") or [None]:
            where = f"variants/{variant['id']}" if variant else "block"
            part = variant or {}
            fields = {f["id"]: f for f in block.get("fields", []) + part.get("fields", [])}
            pins = (pin_ids(block.get("inputs", [])) | pin_ids(block.get("outputs", []))
                    | pin_ids(part.get("inputs", [])) | pin_ids(part.get("outputs", [])))
            args = {}
            if "op" in part:
                command = None
                owner = contract or device  # the commands come from the contract, else from the device type
                if owner is None:
                    self.error(path, f"{where}/op", "'op' needs a block with device.contract or device.device_type")
                else:
                    command = next((c for c in owner.get("commands", []) if c["id"] == part["op"]), None)
                    if command is None:
                        self.error(path, f"{where}/op", f"'{part['op']}' is not a command of {owner['id']}")
                side = None
                if command is not None:
                    sides = [d for d in ("read", "write") if d in command]
                    if "dir" in part:
                        side = command.get(part["dir"])
                        if side is None:
                            self.error(path, f"{where}/dir", f"{part['op']} has no {part['dir']} side")
                    elif len(sides) == 1:
                        side = command[sides[0]]
                    else:
                        self.error(path, f"{where}/dir", f"{part['op']} has a read and a write side: say which ('dir')")
                args = {f["id"]: f for f in (side or {}).get("args", {}).get("fields", [])}
                for name, override in part.get("args", {}).items():
                    at = f"{where}/args/{name}"
                    if command is None:
                        break
                    if name not in args:
                        self.error(path, at, f"not an argument of {part['op']} ({', '.join(args) or 'none'})")
                        continue
                    allowed = self.allowed(args[name])
                    if "fixed" in override and allowed is not None and override["fixed"] not in allowed:
                        self.error(path, f"{at}/fixed", f"{override['fixed']} is not a value of '{name}' ({', '.join(map(str, sorted(allowed)))})")
                    self.hints(path, at, override.get("hints", []), fields, configs, variant_ids)
            for field in fields.values():
                self.field(path, f"{where}/fields/{field['id']}", field, fields, configs, variant_ids)
            for pin in block.get("inputs", []) + part.get("inputs", []):
                for key in ("overrides", "overrides_text"):
                    if pin.get(key) and pin[key] not in fields:
                        self.error(path, f"{where}/inputs/{pin['id']}/{key}", f"'{pin[key]}' is not a field of this block or variant")
            for pin in block.get("outputs", []) + part.get("outputs", []):
                flat = pin.get("flat")
                if flat and (flat["field"] not in fields or flat["position"] not in pins):
                    self.error(path, f"{where}/outputs/{pin['id']}/flat", f"'{flat['field']}' is not a field or '{flat['position']}' not a pin of this block or variant")
            known = set(fields) | set(args) | pins | set(block.get("editor_values", [])) | {"device", "variant"}
            lines = [part.get("header", block.get("header", {})).get("subtitle", "")] + list(part.get("body", block.get("body", [])))
            for line in lines:
                for name in PLACEHOLDER.findall(line):
                    if name not in known:
                        self.error(path, where, f"{{{name}}} is not a field, argument, pin, 'device' or 'variant' here")

    def field(self, path, at, field, fields, configs, variant_ids):
        if "enum" in field:
            if field["enum"] not in self.enums:
                self.error(path, f"{at}/enum", f"'{field['enum']}' is not published (mark it with //#ref-enum)")
            else:
                for key in ("default", "fixed"):
                    if key in field and field[key] not in self.enum_values(field["enum"]):
                        self.error(path, f"{at}/{key}", f"{field[key]} is not a member of {field['enum']}")
        for key in ("default", "fixed"):
            if key in field and "options" in field and field[key] not in {o["value"] for o in field["options"]}:
                self.error(path, f"{at}/{key}", f"{field[key]} is not one of the options")
        if "device_field" in field and fields.get(field["device_field"], {}).get("type") != "device":
            self.error(path, f"{at}/device_field", f"'{field['device_field']}' is not a field of type 'device' of this block or variant")
        self.hints(path, at, field.get("hints", []), fields, configs, variant_ids)

    def hints(self, path, at, hints, fields, configs, variant_ids):
        for number, hint in enumerate(hints):
            if "when" in hint:
                self.condition(path, f"{at}/hints/{number}/when", hint["when"], fields, configs, variant_ids)

    def condition(self, path, at, node, fields, configs, variant_ids):
        for key in ("all", "any"):
            for number, child in enumerate(node.get(key, [])):
                self.condition(path, f"{at}/{key}/{number}", child, fields, configs, variant_ids)
        if "variant" in node:
            names = node["variant"] if isinstance(node["variant"], list) else [node["variant"]]
            for name in names:
                if name not in variant_ids:
                    self.error(path, f"{at}/variant", f"'{name}' is not a variant of the block")
        if "wired" in node and fields.get(node["wired"], {}).get("input", "none") == "none":
            self.error(path, f"{at}/wired", f"'{node['wired']}' is not a field with an input")
        if "field" in node:
            name = node["field"]
            values = [node[k] for k in ("equals", "not") if k in node] + list(node.get("in", []))
            if name.startswith("device."):
                config = configs.get(name.removeprefix("device."))
                if config is None:
                    self.error(path, f"{at}/field", f"'{name}' is not a config field of the block's device")
                    return
                allowed = self.allowed(config)
                for value in values:
                    if allowed is not None and value not in allowed:
                        self.error(path, f"{at}/{name}", f"{value} is not a value of '{config['id']}'")
            elif name not in fields:
                self.error(path, f"{at}/field", f"'{name}' is not a field of this block or variant")


    def controls_check(self):
        """A field's `control` needs what it draws: a slider a number with min, max and a default (where its thumb starts), a
        switch a choice of two options."""
        is_contract = False
        ranged = set()  # fields of a device's commands its `ranges` give a range

        def walk(node, path, where):
            if isinstance(node, dict):
                control = node.get("control")
                if control == "slider" and node.get("type") not in ("number", "integer"):
                    self.error(path, where, "control slider needs a number field")
                # A contract's field may leave the range to the device (`ranges`), and so may a device's own command field that
                # its `ranges` name; anywhere else it has its own.
                if control == "slider" and not ("min" in node and "max" in node) and not is_contract and node.get("id") not in ranged:
                    self.error(path, where, "control slider needs min and max (or a `ranges` entry: a contract field takes them from the device)")
                if control == "slider" and "default" not in node:
                    self.error(path, where, "control slider needs a default: the value its thumb starts at")
                if control == "switch" and not (node.get("type") == "choice" and len(node.get("options", [])) == 2):
                    self.error(path, where, "control switch needs a choice field with exactly two options")
                if node.get("display") == "hex" and node.get("type") not in ("number", "integer"):
                    self.error(path, where, "display hex needs a number field")
                for key, value in node.items():
                    walk(value, path, f"{where}/{node['id']}" if key == "fields" and "id" in node else where)
            elif isinstance(node, list):
                for item in node:
                    walk(item, path, f"{where}/{item['id']}" if isinstance(item, dict) and "id" in item and "control" in item else where)
        for path, document in list(self.contracts.values()) + list(self.devices.values()):
            is_contract = document.get("kind") != "device-definition"
            ranged = {key.split(".", 1)[1] for key in document.get("ranges", {})}
            walk(document, path, document["id"])
        for path, document in self.devices.values():
            provides = document.get("provides", {})
            for name in document.get("contracts", []):
                needs = [f for c in self.contracts.get(name, (None, {}))[1].get("commands", []) for s in ("read", "write")
                         for part in ("args", "returns") for f in ((c.get(s) or {}).get(part) or {}).get("fields", []) if f.get("type") == "channel"]
                if needs and "channels" not in provides and "pins" not in provides:
                    self.error(path, "provides", f"contract {name} has a channel field: the device must give provides.channels (or provides.pins when its pins are its channels)")
            commands = {}
            for name in document.get("contracts", []):
                for c in self.contracts.get(name, (None, {}))[1].get("commands", []):
                    commands.setdefault(c["id"], []).append(c)
            for c in document.get("commands", []):
                commands.setdefault(c["id"], []).append(c)
            for key, r in document.get("ranges", {}).items():
                command, field = key.split(".", 1)
                fields = [
                    f
                    for cmd in commands.get(command, [])
                    for s in ("read", "write") if s in cmd
                    for part in ("args", "returns")
                    for f in (cmd[s].get(part) or {}).get("fields", [])
                ]
                if not any(f["id"] == field for f in fields):
                    self.error(path, f"ranges/{key}", "names no field of a command of the device's contracts or of its own commands")
                config_ids = {f["id"] for f in (document.get("config") or {}).get("fields", [])}
                for i, entry in enumerate(r.get("by_config", [])):
                    for name in list(entry["when"]) + [v for v in (entry["min"], entry["max"], entry.get("default")) if isinstance(v, str)]:
                        if name not in config_ids:
                            self.error(path, f"ranges/{key}/by_config/{i}", f"'{name}' is not a config field of the device")
                if r["min"] >= r["max"]:
                    self.error(path, f"ranges/{key}", "min must be below max")

    def simulation_check(self):
        for path in sim_sources():
            document = load_json(path)
            if document["id"] not in self.devices:
                self.error(path, "id", f"'{document['id']}' is no device type")
            if path.name != f"sim_{document['id']}.json":
                self.error(path, "id", f"the file of '{document['id']}' is sim_{document['id']}.json")
            placed = {}
            for i, group in enumerate(document["groups"]):
                for control in group["controls"]:
                    sides = {control["side"]} if "side" in control else {"set", "driven", "output"}
                    if sides & placed.setdefault(control["key"], set()):
                        self.error(path, f"groups/{i}", f"'{control['key']}' is in the groups twice")
                    placed[control["key"]] |= sides
                    if "{n}" in group["title"] and "{n}" not in control["key"]:
                        self.error(path, f"groups/{i}", f"a group for each number has '{control['key']}', which has no number")
            for key in document.get("summary", []):
                if key not in placed:
                    self.error(path, "summary", f"'{key}' is in no group")


def main():
    checker = Checker()
    checker.devices_check()
    checker.providers_check()
    checker.leads_check()
    checker.mirrors_check()
    checker.ops_check()
    checker.lacks_check()
    checker.controls_check()
    checker.simulation_check()
    count, missing = checker.blocks()
    if checker.problems:
        fail(f"{len(checker.problems)} broken reference(s):\n  " + "\n  ".join(checker.problems))
    print(f"references hold: {len(ops())} ops in C, {len(checker.devices)} devices, {len(checker.contracts)} contracts, {len(checker.providers)} providers, {count} block descriptors")
    if missing:
        print(f"no descriptor yet for {len(missing)} block types: {', '.join(missing)}")


if __name__ == "__main__":
    main()
