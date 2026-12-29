"""Builds a package: compiles its sources with the kit, links them, makes one image per chip, checks what is in it against
the descriptors and packs everything into one file. Nothing of the firmware's sources or of ESP-IDF is needed.
"""
import hashlib
import json
import re
import subprocess
import tempfile
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import _check
import _image
from _image import ImageError
from _kinds import KINDS, Model

MANIFEST = "runit-package.json"
SUFFIX = ".runitpkg"
KEPT = {".c", ".h", ".json", ".md", ".html", ".svg", ".png", ".jpg", ".webp"}  # what of the folder goes into the package
FILE_MAX = 1 << 20
MODELS = "sim_*.c"  # an image of their own, for the simulated board
SIMULATED = "simulated-"  # before the chip: the name of its simulated board among the chips of a kit

COMPILE = [
    "-std=gnu23", "-Os", "-DNDEBUG", "-ffunction-sections", "-fdata-sections", "-fno-jump-tables",
    "-fno-tree-switch-conversion", "-fzero-init-padding-bits=all", "-fstrict-volatile-bitfields", "-mno-target-align",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-enum-conversion",
]
# Three places to link at, each (code, constants, rows): two to find the addresses, one to check them. They are far from
# each other and from the chip's ROM, so every call goes through a word, as it has to on the board.
PLACES = [(0x48000000, 0x3C000000, 0x60000000), (0x49000000, 0x3E000000, 0x64000000),
          (0x4A5A0040, 0x3CD21F80, 0x68000000)]

SCRIPT = """
{rows}
{rom}
SECTIONS
{{
  .code {code:#x} : {{ *(.literal .text .literal.* .text.*{hot}) }}
  .const {const:#x} : {{ {sets} *(.rodata .rodata.* .srodata .srodata.* .data.rel.ro .data.rel.ro.*) }}
  .data : {{ *(.data .data.*) }}
  .bss : {{ *(.bss .bss.* COMMON) }}
  /DISCARD/ : {{ *(.ctors .ctors.* .dtors .dtors.* .init_array .init_array.* .fini_array .fini_array.*
                  .comment .xtensa.info .xt.* .note* .eh_frame .eh_frame.*) }}
}}
"""


def run(command):
    done = subprocess.run([str(c) for c in command], capture_output=True, text=True, encoding="utf-8", errors="replace")
    return done.returncode, done.stderr.strip()


# ---- the folder ---------------------------------------------------------------------------------------------------

def validate(document, schema_path, what):
    try:
        import jsonschema
    except ImportError:
        raise ImageError("the Python package jsonschema is missing: pip install jsonschema") from None
    schema = json.loads(schema_path.read_text(encoding="utf-8"))
    errors = sorted(jsonschema.Draft202012Validator(schema).iter_errors(document), key=lambda e: list(e.absolute_path))
    if errors:
        lines = [f"  {'/'.join(map(str, e.absolute_path)) or '(top)'}: {e.message}" for e in errors[:8]]
        raise ImageError(f"{what} does not fit its schema:\n" + "\n".join(lines))


def load(path, schema_path):
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ImageError(f"{path.name}: {error}") from None
    validate(document, schema_path, path.name)
    return document


def read_folder(folder, kit):
    """(manifest, {kind: its descriptors}, sources, the models' sources) of a package's folder."""
    if not (folder / MANIFEST).is_file():
        raise ImageError(f"{folder} has no {MANIFEST}: start one with `package.py new`")
    manifest = load(folder / MANIFEST, kit.root / "schemas" / "package.schema.json")
    told = {kind: [load(path, kit.root / "schemas" / kind.schema) for path in sorted(folder.glob(kind.descriptors))]
            for kind in KINDS}
    models = sorted(folder.glob(MODELS))
    sources = sorted(set(folder.glob("*.c")) - set(models))
    if not sources:
        raise ImageError("no .c file")
    if len(manifest["name"]) > _image.NAME_MAX:
        raise ImageError(f"the name {manifest['name']} is over {_image.NAME_MAX} characters")
    return manifest, told, sources, models


# ---- one chip -----------------------------------------------------------------------------------------------------

def statics(elf, names):
    """The variables in the sections `names`, for a message."""
    return sorted({re.sub(r"\.\d+$", "", s) for s, _, size, where in elf.symbols if where in names and size})


def check_object(elf, name, rows):
    if any(n.startswith((".ctors", ".init_array", ".dtors", ".fini_array")) for n in elf.loaded()):
        raise ImageError(f"{name} has code that runs before the board starts (a constructor, ERR_MODULE_DEFINE): a "
                         "package has none. Raise the errors of the contracts and of errors.h")
    taken = sorted({symbol for symbol, _, _, where in elf.symbols if where and symbol in rows})
    if taken:
        raise ImageError(f"{name} defines {', '.join(taken)}, which the firmware gives")


def check_linked(elf, own):
    """Nothing but code and constants. `own`: the variables of the package's sources, to tell them from a library's."""
    odd = [name for name in elf.loaded() if name not in (".code", ".const")]
    if not odd:
        return
    found = statics(elf, odd) or odd
    if own.intersection(found):
        raise ImageError(f"static variables: {', '.join(found)}. A package has no memory of its own, and two devices of "
                         "one type would share them: keep them in the device's struct (a block's: in its state)")
    raise ImageError(f"a function of the C library that keeps something between calls ({', '.join(found)}) is not for a "
                     "package. What the firmware gives is in kit.json, rows")


def build_chip(chip, sources, kit, work, manifest):
    """(the image's bytes, warnings) for `chip`: the driver, or for the simulated board the models."""
    info, gcc, rows_of = kit.chips[chip], kit.gcc(chip), kit.rows_for(chip)
    flags = [*info["flags"], f"-specs={kit.root / info['specs']}"]
    includes = [f"-I{kit.root / d}" for d in info["include"]]
    objects, warnings, own, hot = [], [], set(), set()
    for source in sources:
        out = work / f"{source.stem}.{chip}.o"
        failed, errors = run([gcc, *COMPILE, *flags, f"-ffile-prefix-map={source.parent}=.", *includes,
                              "-c", source, "-o", out])
        if failed:
            raise ImageError(f"{source.name} does not compile for {chip}:\n{errors}")
        if errors:
            warnings.append(errors)
        elf = _image.Elf(out.read_bytes())
        check_object(elf, source.name, rows_of)
        own.update(statics(elf, [name for name in elf.loaded() if name.startswith((".data", ".bss"))]))
        hot.update(name for name in elf.executable() if not name.startswith((".text", ".literal")))
        objects.append(out)

    rom = "\n".join(f"PROVIDE({name} = {address});" for name, address in info["rom"].items())
    sets = " ".join(f"PROVIDE(package_set_{i} = .); KEEP(*(.{face['set']})) PROVIDE(package_set_{i}_end = .);"
                    for i, face in enumerate(kit.interfaces) if face["set"])

    def link(number):
        code_at, const_at, rows_at = PLACES[number]
        rows = "\n".join(f"{name} = {_image.row_stand_in(rows_at, *place):#x};" for name, place in rows_of.items())
        script, out = work / f"{chip}.{number}.ld", work / f"{chip}.{number}.elf"
        script.write_text(SCRIPT.format(rows=rows, rom=rom, sets=sets, code=code_at, const=const_at,
                                        hot="".join(f" {name}" for name in sorted(hot))), encoding="utf-8")
        failed, errors = run([gcc, *flags, "-static", "-nostdlib", "-nostartfiles", "-Wl,--gc-sections",
                              "-Wl,--no-warn-rwx-segments", *(f"-Wl,-u,package_set_{i}{end}" for i, face in
                                                              enumerate(kit.interfaces) if face["set"]
                                                              for end in ("", "_end")),
                              "-T", script, "-o", out, *objects, kit.root / info["lib"], "-lc", "-lgcc"])
        if failed:
            names = sorted(set(re.findall(r"undefined reference to [`']([^']+)'", errors)))
            raise ImageError(f"not given to packages: {', '.join(names)}. What is given is in kit.json, rows"
                             if names else "the link failed:\n" + errors)
        elf = _image.Elf(out.read_bytes())
        check_linked(elf, own)
        return elf

    with ThreadPoolExecutor(len(PLACES)) as pool:
        first, second, third = pool.map(link, range(len(PLACES)))
    code, consts, fixes = _image.derive(first, second, *PLACES[:2])

    # Only the modules it works with: those it takes rows from and those it has entries for.
    uses, position = [], {}
    for i, face in enumerate(kit.interfaces):
        needed = max((fix.row + 1 for fix in fixes if fix.kind == _image.ROW and fix.use == i), default=0)
        start = end = 0
        if face["set"]:
            start, end = (first.value(f"package_set_{i}{tail}") - PLACES[0][1] for tail in ("", "_end"))
        if needed or end > start:
            position[i] = len(uses)
            uses.append(_image.Use(face["module"], face["version"], needed, start if end > start else 0, end - start))
    fixes = [fix._replace(use=position[fix.use]) if fix.kind == _image.ROW else fix for fix in fixes]
    data = _image.pack(_image.Image(info["chip"], kit.options, uses, code, consts, fixes, manifest["name"],
                                    tuple(int(n) for n in manifest["version"].split(".")),
                                    _image.SIMULATION if chip.startswith(SIMULATED) else _image.DRIVER))

    code_at, const_at, rows_at = PLACES[2]
    order = {face["module"]: i for i, face in enumerate(kit.interfaces)}
    placed = _image.place(_image.unpack(data), code_at, const_at,
                          lambda module, row: _image.row_stand_in(rows_at, order[module], row))
    if placed != (_image.padded(third.body(".code")), _image.padded(third.body(".const"))):
        raise ImageError("the image put at another address is not what the linker makes for it: a fault of this tool")
    if len(data) > info["image_max"]:
        raise ImageError(f"the image for {chip} takes {len(data)} B and a place on a board has {info['image_max']} B: "
                         f"code {len(code)}, constants {len(consts)}, {len(fixes)} addresses of 4 B")
    return data, warnings


# ---- what is in it ------------------------------------------------------------------------------------------------

def held(image, kit):
    """(kind, what it says about itself) of each entry in an image."""
    modules = {face["module"]: face for face in kit.interfaces}
    for use in image.uses:
        kind = next((k for k in KINDS if k.set == modules[use.module]["set"]), None)
        if kind and use.entries_size:
            for found in kind.read(image, image.consts[use.entries:use.entries + use.entries_size]):
                yield kind, found


def check_models(image, told, kit):
    """Every model is for a device type of this package."""
    modules = {face["module"]: face for face in kit.interfaces}
    numbers = {kind.told(descriptor) for kind in KINDS for descriptor in told[kind]}
    models = [model for use in image.uses if modules[use.module]["set"] == Model.set
              for model in Model.read(image, image.consts[use.entries:use.entries + use.entries_size])]
    if not models:
        raise ImageError(f"{MODELS} has no {Model.define}")
    for model in models:
        if model["number"] not in numbers:
            raise ImageError(f"{Model.define}({model['number']:#06x}, ...) is for no device type of this package")


def check_descriptors(author, told, image, kit):
    """Every entry has its descriptor and agrees with it. What the package holds, for the library."""
    problems, holds = [], []
    entries = list(held(image, kit))
    for kind in KINDS:
        left = {kind.told(descriptor): descriptor for descriptor in told[kind]}
        found = [entry for of, entry in entries if of is kind]
        if len(told[kind]) != len(found):
            problems.append(f"{len(found)} {kind.define}, {len(told[kind])} descriptors {kind.descriptors}")
        for entry in found:
            # By its number; the only two there are belong together also when the number is what is wrong.
            descriptor = left.get(entry["number"]) or (told[kind][0] if len(found) == len(told[kind]) == 1 else None)
            if descriptor is None:
                problems.append(f"no {kind.descriptors} has the number {entry['number']:#06x}")
                continue
            problems += kind.problems(author, descriptor, entry, kit.constants)
            holds.append({"kind": kind.name, "id": descriptor["id"], "number": entry["number"],
                          "alias": descriptor["alias"], "category": descriptor.get("category")})
    if not entries and not problems:
        problems.append("nothing in it: no " + ", no ".join(kind.define for kind in KINDS))
    if problems:
        raise ImageError("the sources and the descriptors differ:\n" + "\n".join(f"  {p}" for p in problems))
    return holds


# ---- the package --------------------------------------------------------------------------------------------------

def build(folder, kit, out_dir):
    """Builds the package of `folder`; (its path, its record, warnings)."""
    folder = Path(folder).resolve()
    manifest, told, sources, models = read_folder(folder, kit)
    held = _check.contents(folder, kit.root / "schemas", told[KINDS[0]], load)
    chips = manifest.get("chips", sorted(chip for chip in kit.chips if not chip.startswith(SIMULATED)))
    of = {chip: sources for chip in chips} | ({SIMULATED + chip: models for chip in chips} if models else {})
    for chip in of:
        if chip not in kit.chips:
            raise ImageError(f"this kit was made without the firmware for {chip}")
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(len(of)) as pool:
        done = dict(zip(of, pool.map(lambda chip: build_chip(chip, of[chip], kit, Path(tmp), manifest), of)))
    record = {"format": _image.FORMAT, "toolchain": kit.toolchain, "contents": held, "images": {}}
    for chip, (data, _) in done.items():
        image = _image.unpack(data)
        if chip.startswith(SIMULATED):
            check_models(image, told, kit)
        else:
            record["holds"] = check_descriptors(manifest["name"].split("/")[0], told, image, kit)
            record["uses"] = [{"module": use.module, "version": use.version, "rows": use.rows} for use in image.uses]
        record["images"][chip] = {"chip": image.chip, "file": f"bin/{chip}.bin", "size": len(data), "code": len(image.code),
                                  "const": len(image.consts), "fixes": len(image.fixes),
                                  "sha256": hashlib.sha256(data).hexdigest()}
    files = {}
    for path in sorted(folder.iterdir()):
        if path.is_file() and (path.suffix in KEPT or path.name == "LICENSE"):
            if path.stat().st_size > FILE_MAX:
                raise ImageError(f"{path.name} is over {FILE_MAX >> 20} MB")
            files[path.name] = path.read_bytes()
    files["build.json"] = (json.dumps(record, indent=2) + "\n").encode()
    files.update({f"bin/{chip}.bin": data for chip, (data, _) in done.items()})

    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / f"{manifest['name'].replace('/', '-')}-{manifest['version']}{SUFFIX}"
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as pack:
        for name, body in files.items():  # one date for all: the same sources give the same file
            entry = zipfile.ZipInfo(name, (2020, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            pack.writestr(entry, body)
    return out, record, sorted({w for _, warnings in done.values() for w in warnings})


def read_package(path):
    """(manifest, record, file names) of a package file, its images checked."""
    with zipfile.ZipFile(path) as pack:
        manifest, record = json.loads(pack.read(MANIFEST)), json.loads(pack.read("build.json"))
        for chip, told in record["images"].items():
            data = pack.read(told["file"])
            if hashlib.sha256(data).hexdigest() != told["sha256"] or _image.unpack(data).chip != told["chip"]:
                raise ImageError(f"{told['file']} is not the one that was built")
        return manifest, record, pack.namelist()


def library(folders, kit, out_dir):
    """Builds every package under `folders` and writes their list, library.json, for the app; (the list, problems). The files
    of the list before that are not in the new one are deleted."""
    found = sorted({manifest.parent for folder in folders for manifest in Path(folder).resolve().rglob(MANIFEST)})
    out_dir, rows, problems = Path(out_dir), [], []

    def one(folder):
        try:
            return folder, build(folder, kit, out_dir), None
        except ImageError as error:
            return folder, None, str(error)

    with ThreadPoolExecutor(3) as pool:
        for folder, built, error in pool.map(one, found):
            if error:
                problems.append(f"{folder}: {error}")
                continue
            path, record, _ = built
            manifest = read_package(path)[0]
            rows.append({**{key: manifest[key] for key in ("name", "version", "license")}, "file": path.name,
                         "size": path.stat().st_size, "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                         "summary": manifest.get("summary", ""), "tags": manifest.get("tags", []), "contents": record["contents"],
                         "holds": record["holds"], "uses": record["uses"],
                         "images": {chip: image["size"] for chip, image in record["images"].items()}})
    taken = {}
    for row in rows:
        for key in [row["name"], *((entry["kind"], entry["number"]) for entry in row["holds"])]:
            if key in taken:
                problems.append(f"{row['name']} and {taken[key]} both have {key}")
            taken[key] = row["name"]
    out_dir.mkdir(parents=True, exist_ok=True)
    listed = out_dir / "library.json"
    before = json.loads(listed.read_text(encoding="utf-8"))["packages"] if listed.is_file() else []
    for gone in {row["file"] for row in before} - {row["file"] for row in rows}:
        (out_dir / gone).unlink(missing_ok=True)
    listed.write_text(json.dumps({"packages": rows}, indent=2) + "\n", encoding="utf-8")
    return rows, problems
