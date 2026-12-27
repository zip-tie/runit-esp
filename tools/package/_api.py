"""API.md of a kit: the guide (guide.md), a whole package (the template), and the reference, made from the headers and the
schemas of the kit so that it says what is there. Written for a person and for a language model that writes a driver."""
import json
import re

SKIPPED = re.compile(r"(_id|_modules|package|package_core|sys_device_package|runit_package|linker_set|module_id|board_timer|sim_package)\.h$")
# What the firmware's modules use of the headers, and no package.
INTERNAL = {"MUST_USE", "ERR_HDR_LEN", "ERR_DATA_MAX", "ERR_CHAIN_MAX", "ERR_MODULE_DEFINE", "ERR_TAGS_DECLARE", "SIM_MODEL_SETS"}
FIRST = ("sys_device_driver.h", "sys_device.h", "err_macros.h", "errors.h", "core_errors.h", "sys_i2c_contract.h", "sys_spi_contract.h",
         "sys_uart_contract.h", "sys_io_driver.h", "sys_io_contract.h", "sys_device_timer.h", "sys_event.h", "board_time.h", "board_mem.h",
         "board_random.h")
SIMULATION = ("sim_i2c.h", "sim.h")
LANGUAGE = {".c": "c", ".json": "json", ".html": "html"}


def items(text):
    """The comments, directives and declarations of a header, in order, with the comment that stands right above each."""
    lines, at, above = text.splitlines(), 0, []
    while at < len(lines):
        line, start = lines[at], at
        if not line.strip():
            if above:
                yield "\n".join(above), "", ""
            above, at = [], at + 1
            continue
        if line.startswith('extern "C" {'):  # around all of a header: its closing brace is alone in a line
            at += 1
            continue
        if line.startswith("/*"):
            while "*/" not in lines[at]:
                at += 1
            at += 1
            above += lines[start:at]
            continue
        if line.startswith("//"):
            above.append(line)
            at += 1
            continue
        if line.startswith("#"):
            while lines[at].rstrip().endswith("\\"):
                at += 1
            kind = "directive"
        else:
            kind, depth = "code", 0
            while True:
                bare = re.sub(r'//.*|/\*.*?\*/|"[^"]*"', "", lines[at])
                depth += bare.count("{") - bare.count("}")
                # A macro that makes declarations (SYS_EVENTS_DECLARE) ends without a semicolon.
                if depth <= 0 and (bare.rstrip().endswith((";", "}")) or re.fullmatch(r"[A-Z_0-9]+\(.*\)\s*", bare)):
                    break
                if at + 1 == len(lines):
                    break
                at += 1
        at += 1
        yield "\n".join(above), kind, "\n".join(lines[start:at])
        above = []


def shown(kind, body, given):
    """What of an item its user needs: None for what is the header's own or not given to packages."""
    if kind == "directive":
        found = re.match(r"#define (\w+)(\([^)]*\))?", body)
        if not found or "__" in found[1] or found[1] in INTERNAL:
            return None
        rows = re.search(r"\bX\(", body)  # a table says what there is: whole
        return re.sub(r" +\\\n", "\n", body) if rows else body if "\\\n" not in body else found[0]
    if body.startswith(("}", "_Static_assert")):
        return None
    inline = re.match(r"(?:MUST_USE )?static inline ([^{]+)\{", body)
    if inline:
        return None if "__" in inline[1] else inline[1].strip() + ";"
    if re.match(r"(typedef|struct|union|enum)\b", body):
        return body
    if body.startswith("extern const"):
        return body if given.intersection(re.findall(r"\w+", body)) else None
    name = re.search(r"(\w+)\s*\(", body)
    if name and body.rstrip().endswith(";"):
        return body if name[1] in given else None
    return body if name and "__" not in name[1] else None


def header(text, given):
    """The part of a header that a package's author uses, as C; "" for none."""
    out = []
    for above, kind, body in items(text):
        if not kind:
            out.append(above)
            continue
        part = shown(kind, body, given)
        if part is not None:
            out.append(f"{above}\n{part}" if above else part)
        elif "@file" in above:
            out.append(above)
    title = re.compile(r"/\* -+").match
    out = [part for part, after in zip(out, [*out[1:], "/* ---"]) if not (title(part) and title(after))]  # of nothing left
    return "\n\n".join(out).strip()


def fields(schema):
    """The fields of a schema as a list: where, what kind, what for."""
    lines = []

    def walk(node, path, depth):
        for name, field in (node.get("properties") or {}).items():
            if name in ("$schema", "schemaVersion", "kind"):
                continue
            inner, place = field, f"{path}{name}"
            if field.get("type") == "array" and isinstance(field.get("items"), dict):
                inner, place = field["items"], f"{place}[]"
            said = field.get("description") or inner.get("description") or ""
            values = inner.get("enum")
            if inner.get("$ref"):
                said += f" See `{inner['$ref'].split('/')[-1]}`."
            if values:
                said += " One of: " + ", ".join(f"`{v}`" for v in values) + "."
            needed = " (needed)" if name in (node.get("required") or []) else ""
            lines.append(f"- `{place}`{needed}: {said.strip() or inner.get('type', 'see the schema')}")
            if depth < 6:
                walk(inner, f"{place}.", depth + 1)

    walk(schema, "", 0)
    for name, part in (schema.get("$defs") or {}).items():
        if part.get("properties"):
            lines.append(f"\n`{name}`: {part.get('description', '')}\n")
            walk(part, "", 0)
    return "\n".join(lines)


def write(guide, template, headers, schemas, given, functions_of_c):
    """The text of API.md. `headers`: {name: path}; `given`: the names a package may call."""
    def order(name):
        return FIRST.index(name) if name in FIRST else len(FIRST) + name.endswith("_errors.h")

    parts = [guide.read_text(encoding="utf-8").rstrip(), "# A whole package", "What `package.py new` starts from."]
    for path in sorted(template.iterdir(), key=lambda p: ("runit-package.json", "device_lm75.c", "device_lm75.json").index(p.name)
                       if p.name.startswith(("runit", "device")) else 9):
        parts.append(f"## {path.name}\n\n```{LANGUAGE[path.suffix]}\n{path.read_text(encoding='utf-8').rstrip()}\n```")
    parts += ["# Reference: C", "Everything `runit_package.h` opens, header by header. A macro without its text here is one to call, not to read.",
              "Of the C library: " + ", ".join(f"`{name}`" for name in functions_of_c) + ", and every other function that keeps nothing between "
              "calls and needs no system (`strlen`, `abs`, `fabsf`, `floorf`)."]
    told = [name for name in headers if not SKIPPED.search(name) and name not in SIMULATION]
    for title, names in (("", sorted(told, key=lambda n: (order(n), n))), ("# Reference: simulation", SIMULATION)):
        if title:
            parts += [title, "What `sim_package.h` opens, for `sim_<id>.c` only."]
        for name in (n for n in names if n in headers):
            text = header(headers[name].read_text(encoding="utf-8"), given)
            if re.search(r"^(?!\s*(/\*|\*|//|$))", text, re.M):
                parts.append(f"## {name}\n\n```c\n{text}\n```")
    parts.append("# Reference: the JSON files")
    for path in schemas:
        schema = json.loads(path.read_text(encoding="utf-8"))
        parts.append(f"## {path.name.replace('.schema.json', '')}\n\n{schema.get('description', '')}\n\n{fields(schema)}")
    return "\n\n".join(parts) + "\n"
