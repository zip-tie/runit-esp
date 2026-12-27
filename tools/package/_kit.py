"""The kit packages are built with (kit.json and what it names): the headers the firmware's interfaces open, their helpers
compiled for each chip, what the firmware gives. `make` writes one from this repository and its firmware builds; `Kit`
reads one. A kit has no source of the firmware and needs no ESP-IDF, only its compiler.
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import _image
from _build import COMPILE, run
from _image import ImageError
from _kinds import KINDS

HERE = Path(__file__).resolve().parent
TOOL_FILES = ("package.py", "_build.py", "_image.py", "_kinds.py", "_kit.py", "README.md")
RECORD = "package_abi.json"
EXE = ".exe" if os.name == "nt" else ""


class Kit:
    """A kit on disk."""

    def __init__(self, root, toolchain=None):
        self.root = Path(root).resolve()
        if not (self.root / "kit.json").is_file():
            raise ImageError(f"no kit in {self.root}: make one with `package.py kit` in runit-esp")
        info = json.loads((self.root / "kit.json").read_text(encoding="utf-8"))
        self.options, self.constants, self.toolchain = info["options"], info["constants"], info["toolchain"]
        self.interfaces, self.chips = info["interfaces"], info["chips"]
        self.rows = {name: (i, row) for i, face in enumerate(self.interfaces) for row, name in enumerate(face["rows"])}
        self.bin = find_toolchain(toolchain)

    def gcc(self, chip):
        return self.bin / f"xtensa-{chip}-elf-gcc{EXE}"


def find_toolchain(given=None):
    """The folder of xtensa-esp32-elf-gcc: --toolchain or RUNIT_TOOLCHAIN, PATH, or where ESP-IDF's installers put it."""
    name = "xtensa-esp32-elf-gcc"
    given = given or os.environ.get("RUNIT_TOOLCHAIN")
    if given:
        for folder in (Path(given), Path(given) / "bin"):
            if shutil.which(name, path=str(folder)):
                return folder
        raise ImageError(f"no {name} in {given}")
    on_path = shutil.which(name)
    if on_path:
        return Path(on_path).parent
    roots = [os.environ.get("IDF_TOOLS_PATH"), Path.home() / ".espressif", "C:/Espressif"]
    for root in (Path(r) for r in roots if r):
        for tools in (root, root / "tools"):
            found = sorted(tools.glob("xtensa-esp-elf/*/xtensa-esp-elf/bin"))
            if found:
                return found[-1]
    raise ImageError(f"{name} not found: install Espressif's xtensa-esp-elf toolchain and give its folder in "
                     "--toolchain or RUNIT_TOOLCHAIN")


# ---- the interfaces, from the C sources ---------------------------------------------------------------------------

def macro(text, name):
    """The number of a #define: 3u or (1u << 2)."""
    found = re.search(rf"#define {name}\s+\(?(\w+?)u?\s*(?:<<\s*(\d+)\))?\s*(?://.*|/\*.*)?$", text, re.M)
    if not found:
        raise ImageError(f"{name} not found")
    return int(found[1], 0) << int(found[2] or 0)


def rows_of(text, name):
    """The rows of <name>_ROWS, in their order."""
    body = re.search(rf"#define {name}_ROWS\(X\)((?:.*\\\n)*.*)", text)
    if not body:
        raise ImageError(f"{name}_ROWS not found")
    return re.findall(r"\bX\((\w+)\)", body[1])


def interfaces(components):
    """Every PACKAGE_INTERFACE_DEFINE of the firmware, by its module's number (package.h, "An interface")."""
    found = []
    sources = [p for p in components.rglob("*.c") if "host_test" not in p.parts]
    for source in sources:
        for name, module in re.findall(r"^PACKAGE_INTERFACE_DEFINE\((\w+), (\w+), [^)]+\)", source.read_text(encoding="utf-8"),
                                       re.M):
            header = source.with_suffix(".h")
            text = header.read_text(encoding="utf-8")
            entries = re.search(rf"#define {name}_SET (\w+)", text)
            helpers = [(header.parent / path).resolve() for path in re.findall(r"^//#package-helpers (\S+)", text, re.M)]
            found.append({"name": name, "module": module_number(components, module), "version": macro(text, f"{name}_VERSION"),
                          "set": entries[1] if entries else None, "rows": rows_of(text, name), "header": header,
                          "helpers": sorted(c for h in helpers for c in h.rglob("*.c") if "host_test" not in c.parts)})
    if not found:
        raise ImageError(f"no PACKAGE_INTERFACE_DEFINE under {components}")
    return sorted(found, key=lambda face: face["module"])


def module_number(components, name):
    for header in components.rglob("*_id.h"):
        found = re.search(rf"MODULE_ID_DECLARE\({name}, (0x\w+)\)", header.read_text(encoding="utf-8"))
        if found:
            return int(found[1], 16)
    raise ImageError(f"{name} is not declared")


# ---- making one ---------------------------------------------------------------------------------------------------

class Firmware:
    """A built firmware: what a kit takes from it."""

    def __init__(self, folder, components, faces):
        self.folder = Path(folder).resolve()
        try:
            about = json.loads((self.folder / "project_description.json").read_text(encoding="utf-8"))
            commands = json.loads((self.folder / "compile_commands.json").read_text(encoding="utf-8"))
            flags = (self.folder / "toolchain" / "cflags").read_text(encoding="utf-8").split()
        except OSError as error:
            raise ImageError(f"{self.folder} is not a built firmware (tools/idf): {error}") from None
        self.chip, self.idf = about["target"], Path(about["idf_path"])
        self.gcc = Path(about["c_compiler"]).parent / f"xtensa-{self.chip}-elf-gcc{EXE}"
        self.flags = [flag for flag in flags if flag.startswith(("-m", "-f"))]
        self.config = self.folder / "runit_config"
        by_file = {Path(c["file"]).resolve(): c["command"] for c in commands}
        self.roots = []  # the include folders of the interfaces' sources: what their REQUIRES open
        for face in faces:
            command = by_file.get(face["header"].with_suffix(".c"))
            if command is None:
                raise ImageError(f"{self.folder} was built without {face['header'].stem}: build it again")
            for found in re.findall(r'-I("[^"]+"|\S+)', command):
                root = Path(found.strip('"')).resolve()
                if root not in self.roots and (root == self.config or components in root.parents):
                    self.roots.append(root)
        self.components = components

    def home(self, root):
        """The folder of the kit that stands for an include folder."""
        return Path("include") / (self.chip if root == self.config else root.relative_to(self.components))

    def reached(self, common, header):
        """The headers a header includes, itself too: {path: include folder}."""
        text = output(common, "-M", header).replace("\\\n", " ").replace("\\ ", "\0")
        found = {}
        for path in (Path(p.replace("\0", " ")).resolve() for p in text.split()[1:]):
            root = max((r for r in self.roots if r in path.parents), key=lambda r: len(r.parts), default=None)
            if root:
                found[path] = root
            elif self.gcc.parents[1] not in path.parents:  # not the compiler's own either
                raise ImageError(f"{header.name} reaches {path}, which a package cannot have")
        return found


def output(common, *args):
    done = subprocess.run([str(a) for a in (*common, *args)], capture_output=True, text=True, encoding="utf-8")
    if done.returncode:
        raise ImageError(f"{Path(args[-1]).name} does not stand on its own:\n{done.stderr[:1500]}")
    return done.stdout


def text_by_file(preprocessed):
    """What each file adds to a preprocessed source (its line markers tell), without its spacing."""
    texts, name = {}, None
    for line in preprocessed.splitlines():
        marker = re.match(r'# \d+ "([^"]*)"', line)
        if marker:
            name = marker[1].replace("\\\\", "/").replace("\\", "/")
        elif line.strip():
            texts.setdefault(name, []).append(" ".join(line.split()))
    return {Path(name).resolve(): " ".join(lines) for name, lines in texts.items() if not name.startswith("<")}


def make(esp, builds, out, accept=False):
    """Writes the kit to `out` from the firmware in `esp`, built in `builds`; what it holds, for a message."""
    components, out = esp / "components", Path(out).resolve()
    faces = interfaces(components)
    if out.exists():
        if not (out / "kit.json").is_file():
            raise ImageError(f"{out} is there and is not a kit")
        shutil.rmtree(out)

    rows = {name for face in faces for name in face["rows"]}
    chips, options, version = {}, set(), None
    for firmware in [Firmware(build, components, faces) for build in builds]:
        chip, gcc = firmware.chip, firmware.gcc
        lib = out / "lib" / chip
        lib.mkdir(parents=True)
        specs = lib / "picolibc.specs"
        shutil.copyfile(firmware.folder / "specs" / "picolibc.specs", specs)
        common = [gcc, *firmware.flags, f"-specs={specs}", "-std=gnu23", *(f"-I{root}" for root in firmware.roots)]

        # The headers. One belongs to the first interface that opens it; the ones with fewer come first.
        opened, used = {face["name"]: firmware.reached(common, face["header"]) for face in faces}, set()
        known = set()
        for face in sorted(faces, key=lambda f: len(opened[f["name"]])):
            own = {path: root for path, root in opened[face["name"]].items() if path not in known}
            known.update(own)
            for path, root in own.items():
                target = out / firmware.home(root) / path.relative_to(root)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, target)
                used.add(root)
            texts = text_by_file(output(common, "-E", face["header"]))
            text = "\n".join(texts[path] for path in sorted(own) if path in texts and path != face["header"])
            face.setdefault("headers", {})[chip] = hashlib.sha256(text.encode()).hexdigest()
        options.add(int("CONFIG_ERRORS_INFO 1" in (firmware.config / "kconfig" / "errors.h").read_text(encoding="utf-8")))

        def compiled(source):
            obj = lib / f"{source.stem}.o"
            failed, errors = run([*common, *COMPILE, f"-ffile-prefix-map={source.parent}=.", "-c", source, "-o", obj])
            if failed:
                raise ImageError(f"{source.name} does not compile for {chip}:\n{errors[:1500]}")
            defined = {name for name, _, _, where in _image.Elf(obj.read_bytes()).symbols if where}
            return None if defined & rows else obj  # what has a row stays in the firmware

        with ThreadPoolExecutor(4) as pool:
            objects = [obj for obj in pool.map(compiled, [c for face in faces for c in face["helpers"]]) if obj]
        failed, errors = run([str(gcc).replace("-gcc", "-ar"), "rcsD", lib / "libhelpers.a", *objects])
        if failed:
            raise ImageError(errors)
        for obj in lib.glob("*.o"):
            obj.unlink()

        ld = firmware.idf / "components" / "esp_rom" / chip / "ld" / f"{chip}.rom.libgcc.ld"
        chips[chip] = {
            "flags": firmware.flags,
            # The firmware's order, with the folders that only hold one the headers were reached through.
            "include": [firmware.home(root).as_posix() for root in firmware.roots
                        if root in used or any(root in u.parents for u in used)],
            "lib": f"lib/{chip}/libhelpers.a", "specs": f"lib/{chip}/picolibc.specs",
            "rom": dict(re.findall(r"^(__\w+) = (0x[0-9a-f]+);", ld.read_text(encoding="utf-8"), re.M))}
        version = version or subprocess.run([str(gcc), "-dumpfullversion"], capture_output=True, text=True).stdout.strip()
    if len(options) != 1:
        raise ImageError("the firmware builds have other options (CONFIG_ERRORS_INFO)")

    try:
        for face in faces:
            check_record(face["header"].parent / RECORD, face, accept)
    except ImageError:
        shutil.rmtree(out)  # half a kit, which the next run would take for something else
        raise
    for name in TOOL_FILES:
        shutil.copyfile(HERE / name, out / name)
    shutil.copytree(HERE / "template", out / "template")
    (out / "schemas").mkdir()
    for name in {"package.schema.json", *(kind.schema for kind in KINDS)}:
        shutil.copyfile(esp / "schemas" / name, out / "schemas" / name)
    device_h = (components / "sys" / "sys_device" / "sys_device.h").read_text(encoding="utf-8")
    (out / "kit.json").write_text(json.dumps({
        "options": options.pop(), "toolchain": f"xtensa-esp-elf gcc {version}",
        "constants": {"SYS_DEVICE_OP_LOCAL": macro(device_h, "SYS_DEVICE_OP_LOCAL")},
        "interfaces": [{key: face[key] for key in ("name", "module", "version", "set", "rows")} for face in faces],
        "chips": chips}, indent=2) + "\n", encoding="utf-8")
    listed = ", ".join(f"{face['name']} {face['version']} ({len(face['rows'])} rows)" for face in faces)
    return f"{out}: {listed}, for {', '.join(sorted(chips))}"


def check_record(path, face, accept):
    """Stops when what packages are compiled with has changed and nobody said what that means for those already out."""
    known = json.loads(path.read_text(encoding="utf-8")) if path.is_file() else {"version": 0, "rows": [], "headers": {}}
    name, version = face["name"], face["version"]
    same = known["version"] == version
    if same and face["rows"][:len(known["rows"])] != known["rows"]:
        raise ImageError(f"a row of {name} was moved, renamed or removed: packages use rows by their number. Put it back "
                         f"and add new ones at the end, or raise {name}_VERSION")
    if same and not accept and any(known["headers"].get(chip, now) != now for chip, now in face["headers"].items()):
        raise ImageError(f"the headers {name} opens to packages have changed since version {version} was recorded. If a "
                         "package built before still works, record them: `package.py kit --accept`. If not (another "
                         f"signature or struct), raise {name}_VERSION first")
    now = {"version": version, "rows": face["rows"], "headers": {**(known["headers"] if same else {}), **face["headers"]}}
    if now != known:
        path.write_text(json.dumps(now, indent=2) + "\n", encoding="utf-8", newline="\n")
