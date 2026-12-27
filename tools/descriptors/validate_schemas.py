"""Checks that every descriptor conforms to its schema, and that every enum a descriptor names is published in enums.json.

  device.schema.json       components/devices/**/ and packages/*/, device_*.json
  package.schema.json      packages/*/runit-package.json
  device-part.schema.json  part_*.json next to the driver of the device type
  contract.schema.json     components/**/contract_*.json
  provider.schema.json     components/providers/**/provider_*.json (its config fields are contract.schema.json's)
  vm-block.schema.json     block_*.json, of components/vm/vm_blocks/** or next to a driver
  sim-device.schema.json   tests/qemu/components/sim_hw/descriptors/ and packages/*/, sim_*.json
  errors.schema.json       components/core/errors/errors.json
  error-texts.schema.json  components/**/errors_<module>.json (the message templates of a module's errors)
  board.schema.json        <--boards DIR>/board*.json (only with --boards)
  enums.schema.json        <bundle>/common/enums.json (when generated)
  limits.schema.json       <bundle>/common/limits.json (when generated)
  every file of the bundle against the schema its `$schema` names

An `"enum": "<name>"` of a field (type `enum`) and an `enum_ref` of an error field must name a group of enums.json.

Needs the jsonschema package (pip install -r tools/descriptors/requirements.txt).
Usage: python tools/descriptors/validate_schemas.py [--out DIR] [--boards DIR]
"""
import posixpath

from _common import BOARDS_DIR, BUNDLE, COMPONENTS_DIR, PACKAGES_DIR, SCHEMAS_DIR, SIM_DIR, fail, load_json, rel, sim_sources, sources
from generate_enums import scan as scan_enums

try:
    from jsonschema import Draft202012Validator
    from referencing import Registry, Resource
except ImportError:
    fail("the jsonschema package is missing: pip install -r tools/descriptors/requirements.txt")

ENUMS = BUNDLE / "common" / "enums.json"
LIMITS = BUNDLE / "common" / "limits.json"
FIRMWARE = BUNDLE / "common" / "firmware.json"
GATHERED = (BUNDLE / "common" / "packages.json", BUNDLE / "common" / "guides.json")  # of files checked on their own


def descriptors(prefix):
    return [p for p in sources(".json") if p.name.startswith(prefix)]


def checks():
    """[(schema file name, [paths])] of every file to validate."""
    found = [
        ("device.schema.json", descriptors("device_")),
        ("contract.schema.json", descriptors("contract_")),
        ("provider.schema.json", descriptors("provider_")),
        ("vm-block.schema.json", descriptors("block_")),
        ("sim-device.schema.json", sim_sources()),
        ("device-part.schema.json", descriptors("part_")),
        ("package.schema.json", descriptors("runit-package")),
        ("errors.schema.json", [COMPONENTS_DIR / "core" / "errors" / "errors.json"]),
        ("error-texts.schema.json", descriptors("errors_")),
    ]
    if BOARDS_DIR is not None:
        if not BOARDS_DIR.is_dir():
            fail(f"--boards {BOARDS_DIR}: not a folder")
        found.append(("board.schema.json", sorted(BOARDS_DIR.glob("board*.json"))))
    for path in (ENUMS, LIMITS, FIRMWARE):
        if path.exists():
            found.append((path.stem + ".schema.json", [path]))
    return found


def enum_names(node):
    """Every enum group name a descriptor refers to: `{"type": "enum", "enum": name}` and `{"enum_ref": name}`."""
    if isinstance(node, dict):
        if node.get("type") == "enum" and isinstance(node.get("enum"), str):
            yield node["enum"]
        if isinstance(node.get("enum_ref"), str):
            yield node["enum_ref"]
        for value in node.values():
            yield from enum_names(value)
    elif isinstance(node, list):
        for value in node:
            yield from enum_names(value)


def schema_problem(path, document, schema_name):
    """A problem when a file next to the code does not point its `$schema` at schemas/<schema_name>."""
    ref = document.get("$schema")
    if not isinstance(ref, str):
        return "no $schema"
    if not {COMPONENTS_DIR, PACKAGES_DIR, SIM_DIR} & set(path.resolve().parents):
        return None
    if posixpath.basename(ref) != schema_name or (path.parent / ref).resolve() != (SCHEMAS_DIR / schema_name).resolve():
        return f"$schema is {ref}, expected the path to schemas/{schema_name}"
    return None


def main():
    problems, checked = [], 0
    published = set(scan_enums()[0])
    schemas = {path.name: load_json(path) for path in sorted(SCHEMAS_DIR.glob("*.schema.json"))}
    if not schemas:
        fail(f"no schema in {rel(SCHEMAS_DIR)}")
    # A schema may use another's definitions by its $id (provider.schema.json takes contract.schema.json's field).
    registry = Registry().with_resources((s["$id"], Resource.from_contents(s)) for s in schemas.values() if "$id" in s)
    validators = {name: Draft202012Validator(schema, registry=registry) for name, schema in schemas.items()}
    for schema_name, paths in checks():
        for path in paths:
            if not path.exists():
                problems.append(f"{rel(path)}: not found (expected by {schema_name})")
                continue
            checked += 1
            document = load_json(path)
            problem = schema_problem(path, document, schema_name)
            if problem:
                problems.append(f"{rel(path)}: {problem}")
            for error in sorted(validators[schema_name].iter_errors(document), key=lambda e: list(map(str, e.path))):
                where = "/".join(map(str, error.path)) or "(root)"
                problems.append(f"{rel(path)}: {where}: {error.message[:140]}")
            for name in sorted(set(enum_names(document)) - published):
                problems.append(f"{rel(path)}: enum '{name}' is not published (mark it with //#ref-enum)")
    bundled = 0
    for path in sorted(BUNDLE.rglob("*.json")) if BUNDLE.is_dir() else []:
        if path.parent == BUNDLE / "schemas" or path == BUNDLE / "bundle.json" or path in (ENUMS, LIMITS, *GATHERED):
            continue
        document = load_json(path)
        ref = document.get("$schema", "")
        name = posixpath.basename(ref)
        if name not in validators or not (path.parent / ref).exists():
            problems.append(f"{rel(path)}: $schema {ref!r} does not name a schema of the bundle")
            continue
        bundled += 1
        for error in validators[name].iter_errors(document):
            problems.append(f"{rel(path)}: {'/'.join(map(str, error.path)) or '(root)'}: {error.message[:140]}")
    if problems:
        fail(f"{len(problems)} problem(s) in {checked} descriptors:\n  " + "\n  ".join(problems))
    extra = f", {bundled} bundle copies" if bundled else ""
    print(f"{checked} descriptors conform to their schemas{extra}; every named enum is published ({len(published)} groups)")


if __name__ == "__main__":
    main()
