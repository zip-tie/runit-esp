"""What a package holds beside its code: the block, the drawing, the simulation's controls and the guide. Each has to belong
to a device type of the package and hold nothing the app would refuse."""
from html.parser import HTMLParser

from _image import ImageError
from _kinds import Device

FILES = {  # which files, and their schema
    "block": ("block_*.json", "vm-block.schema.json"),
    "part": ("part_*.json", "device-part.schema.json"),
    "simulation": ("sim_*.json", "sim-device.schema.json"),
}
GUIDE = "guide.html"
OP_BLOCK_FIELDS, OP_BLOCK_RESULTS = 6, 4  # VM_DEV_FIELDS_MAX, VM_DEV_RESULTS_MAX

SVG = {"svg", "g", "path", "circle", "rect", "line", "text"}
# A guide is a page of its own in a sandboxed frame of the app: its styles and scripts are its own. Refused is what the frame
# or the page's policy would not let work anyway.
GUIDE_REFUSED = {"html", "head", "body", "title", "meta", "base", "link", "iframe", "frame", "object", "embed", "form"}
SVG_ATTRIBUTES = {
    "class", "viewbox", "preserveaspectratio", "d", "cx", "cy", "r", "x", "y", "x1", "x2", "y1", "y2", "rx", "ry", "width",
    "height", "pathlength", "transform"}
DRAWING_TAGS = SVG - {"svg", "text"}
DRAWING_ATTRIBUTES = SVG_ATTRIBUTES | {"data-turn"}
OPEN_ENDED = {"br", "hr", "img", "input", "col", "wbr", "area", "source", "track"}


class Markup(HTMLParser):
    """The tags and attributes of a text; what is not allowed ends up in `problems`."""

    def __init__(self, tags, attributes, files=()):
        super().__init__()
        self.tags, self.attributes, self.files = tags, attributes, files
        self.problems, self.open, self.headings = [], [], []

    def has_tag(self, tag):
        return tag in self.tags

    def has_attribute(self, name):
        return name in self.attributes

    def handle_starttag(self, tag, attrs):
        if not self.has_tag(tag):
            self.problems.append(f"<{tag}> is not allowed")
        for name, value in attrs:
            if not self.has_attribute(name):
                self.problems.append(f"{name} of <{tag}> is not allowed")
            elif name == "href" and not (value or "").startswith(("https://", "#")):
                self.problems.append(f"the link {value} is not https")
            elif name == "src" and value not in self.files:
                self.problems.append(f"the picture {value} is not in the folder")
        if tag not in OPEN_ENDED:
            self.open.append(tag)
        if tag == "h1":
            self.headings.append(tag)

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        if tag not in OPEN_ENDED:
            self.open.pop()

    def handle_endtag(self, tag):
        if not self.open or self.open.pop() != tag:
            self.problems.append(f"</{tag}> closes nothing")

    def handle_decl(self, decl):
        self.problems.append("it is a part of a page: no <!doctype>, <html> or <body>")

    def end(self):
        self.close()
        if self.open:
            self.problems.append(f"<{self.open[-1]}> is not closed")
        return self.problems


class Guide(Markup):
    """A guide has any element and attribute but those of GUIDE_REFUSED; its links and pictures are held as everywhere."""

    def __init__(self, files):
        super().__init__(None, None, files)

    def has_tag(self, tag):
        return tag not in GUIDE_REFUSED

    def has_attribute(self, name):
        return True


def guide_problems(text, pictures):
    reader = Guide(pictures)
    reader.feed(text)
    return reader.end()


def markup(text, tags, attributes, files=()):
    reader = Markup(tags, attributes, files)
    reader.feed(text)
    return reader.end()


def arguments(side):
    found = (side or {}).get("args", {})
    return found if isinstance(found, list) else found.get("fields", [])


def block_problems(block, devices):
    """A block of a package runs the own commands of one of its device types."""
    if block["integration"] != "device":
        yield "\"integration\" has to be \"device\": a package has no block with code of its own"
        return
    device = devices.get(block["device"]["device_type"])
    if device is None:
        yield f"device_type {block['device']['device_type']} is none of this package"
        return
    commands = {c["id"]: c for c in device.get("commands", [])}
    for variant in block["variants"]:
        where = f"variant {variant['id']}"
        command = commands.get(variant.get("op"))
        if command is None:
            yield f"{where}: op {variant.get('op')} is no command of {device['id']}"
            continue
        sides = [s for s in ("read", "write") if s in command]
        side = variant.get("dir", sides[0] if len(sides) == 1 else None)
        if side not in sides:
            yield f"{where}: say with \"dir\" whether it reads or writes {command['id']}"
            continue
        fields = arguments(command[side])
        if len(fields) > OP_BLOCK_FIELDS:
            yield f"{where}: {command['id']} takes {len(fields)} values, a block has {OP_BLOCK_FIELDS} inputs"
        for name in variant.get("args", {}):
            if name not in {f["id"] for f in fields}:
                yield f"{where}: {name} is no argument of {command['id']}"
        returns = command[side].get("returns") or {}
        values = [f["id"] for f in returns.get("fields", [])] or (["result"] if returns else [])
        values = [v for v in values if v not in {f["id"] for f in fields}]
        if side == "read" and len(values) > OP_BLOCK_RESULTS:
            yield f"{where}: {command['id']} answers {len(values)} values, a block has {OP_BLOCK_RESULTS} outputs"
        for name in variant.get("returns", {}):
            if name not in values:
                yield f"{where}: {name} is no value of {command['id']}"
    codes = {0} | {Device.OWN_OPS << 8 | c["op"] for c in commands.values() if "write" in c}
    for field in block.get("fields", []):
        for option in field.get("options", []) if field["id"] == "idle" else []:
            if option["value"] not in codes:
                yield f"idle option {option['alias']}: {option['value']} is not 0 or 0xFF00 + the op of a command that writes"


def drawings(part):
    looks = [part, *part.get("looks", {}).values(), *([part["repeat"]] if "repeat" in part else [])]
    return [item for look in looks for item in look["drawing"] if isinstance(item, str)]


def part_problems(part, devices):
    if part.get("device") not in devices:
        yield f"device {part.get('device')} is none of this package"
        return
    for text in drawings(part):
        yield from markup(text, DRAWING_TAGS, DRAWING_ATTRIBUTES)
    fields = {f["id"].split("[")[0] for f in devices[part["device"]].get("config", {}).get("fields", [])}
    for connector in part["connectors"]:
        for pin in connector["pins"]:
            name = pin.split("=")[0]
            head = name.split(".")[0].split("[")[0]
            if head not in fields | {"power", "pin", "through", "nc"}:
                yield f"connector {connector['id']}: {name} is no setting of {part['device']}, nor power, pin, through or nc"


def contents(folder, schemas, devices, read):
    """What of the folder is there beside the code, checked: {kind: [ids]}. `read(path, schema)` gives a valid document."""
    held, problems = {}, []
    by_id = {device["id"]: device for device in devices}
    pictures = {p.name for p in folder.iterdir() if p.suffix in (".png", ".svg", ".jpg", ".webp")}
    for kind, (pattern, schema) in FILES.items():
        for path in sorted(folder.glob(pattern)):
            document = read(path, schemas / schema)
            found = {"block": block_problems, "part": part_problems}.get(kind)
            wrong = list(found(document, by_id)) if found else \
                [] if document["id"] in by_id else [f"id {document['id']} is no device type of this package"]
            problems += [f"{path.name}: {p}" for p in wrong]
            held.setdefault(kind, []).append(document["id"])
    guide = folder / GUIDE
    if guide.is_file():
        found = guide_problems(guide.read_text(encoding="utf-8"), pictures)
        problems += [f"{GUIDE}: {p}" for p in dict.fromkeys(found)]
        held["guide"] = [GUIDE]
    if problems:
        raise ImageError("\n".join(problems))
    return held

