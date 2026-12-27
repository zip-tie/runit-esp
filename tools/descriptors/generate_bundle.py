"""Collects the descriptors that live next to the code into one bundle folder, which the app takes by firmware version.

  <bundle>/devices/     device_*.json                         (components/devices/**/, packages/*/)
  <bundle>/contracts/   contract_*.json with scope "device"   (components/sys/** and others)
  <bundle>/services/    contract_*.json with scope "system"
  <bundle>/providers/   provider_*.json                       (components/providers/**/)
  <bundle>/blocks/      block_*.json                          (components/vm/vm_blocks/**/, next to a driver)
  <bundle>/parts/       part_*.json, how a device type looks  (next to a driver)
  <bundle>/simulation/  sim_*.json                            (tests/qemu/components/sim_hw/descriptors/, packages/*/)
  <bundle>/common/      packages.json (the packages and their device types), guides.json (each device type's guide.html), errors.json, enums.json, limits.json (the last two written by their generators), board*.json (--boards)
  <bundle>/schemas/     the schemas, so the bundle validates on its own
  <bundle>/bundle.json  what the bundle is: its format version and the firmware version (git describe) it was made from

A copy is the same JSON with `$schema` first, pointing at <bundle>/schemas/. A block's copy also gets `wire_id` and
`state_len`, read from its C definition (_blocks.py); the descriptor next to the code holds neither. Files of the bundle
that no longer come from anything are deleted. Nothing in the bundle is edited by hand. The default bundle is
dist/descriptors (ignored by git); --out DIR or RUNIT_BUNDLE_OUT puts it elsewhere.

Usage: python tools/descriptors/generate_bundle.py [--out DIR] [--boards DIR]
"""
import gzip
import json
import subprocess

from _blocks import DEVICE_OP_BLOCK, block_numbers, state_lengths
from _common import (BOARDS_DIR, BUNDLE, COMPONENTS_DIR, PACKAGES_DIR, ROOT, SCHEMAS_DIR, fail, load_json, read, rel, render,
                     schema_ref, sim_sources, sources, write_text)

BUNDLE_FORMAT = 1
ERRORS = COMPONENTS_DIR / "core" / "errors" / "errors.json"
GENERATED_ELSEWHERE = {"common/enums.json", "common/limits.json", "common/firmware.json"}  # written by generate_enums.py / generate_limits.py / generate_firmware.py
MANIFEST = "bundle.json"
COMPACT_PACK = "bundle.pack.json.gz"


def guard():
    """Refuses a bundle folder whose files this script could delete by mistake."""
    if BUNDLE == ROOT or BUNDLE in ROOT.parents or BUNDLE.parent == BUNDLE:
        fail(f"--out {BUNDLE}: the bundle needs a folder of its own")
    for kept in (COMPONENTS_DIR, PACKAGES_DIR, SCHEMAS_DIR, ROOT / "config", ROOT / "main", ROOT / "tools"):
        if BUNDLE == kept or kept in BUNDLE.parents:
            fail(f"--out {BUNDLE}: inside {rel(kept)}, which is kept in git")
    foreign = [p for p in BUNDLE.rglob("*") if p.is_file() and p.relative_to(BUNDLE).as_posix() not in GENERATED_ELSEWHERE] \
        if BUNDLE.is_dir() else []
    if foreign and not (BUNDLE / MANIFEST).exists():
        fail(f"--out {BUNDLE}: not empty and not a bundle (no {MANIFEST}): choose an empty folder")


def plan():
    """{path in the bundle: (source file, schema file)} of every descriptor copy."""
    files = {}
    for path in sources(".json"):
        if path.name.startswith("device_"):
            target, schema = f"devices/{path.name}", "device.schema.json"
        elif path.name.startswith("contract_"):
            scope = load_json(path).get("scope", "device")
            target, schema = f"{'services' if scope == 'system' else 'contracts'}/{path.name}", "contract.schema.json"
        elif path.name.startswith("provider_"):
            target, schema = f"providers/{path.name}", "provider.schema.json"
        elif path.name.startswith("part_"):
            target, schema = f"parts/{path.name}", "device-part.schema.json"
        elif path.name.startswith("block_"):
            target, schema = f"blocks/{path.name}", "vm-block.schema.json"
        else:
            continue
        if target in files:
            fail(f"{rel(path)} and {rel(files[target][0])} would both become {target} of the bundle")
        files[target] = (path, schema)
    files.update({f"simulation/{path.name}": (path, "sim-device.schema.json") for path in sim_sources()})
    files["common/errors.json"] = (ERRORS, "errors.schema.json")
    if BOARDS_DIR is not None:
        if not BOARDS_DIR.is_dir():
            fail(f"--boards {BOARDS_DIR}: not a folder")
        for board in sorted(BOARDS_DIR.glob("board*.json")):
            files[f"common/{board.name}"] = (board, "board.schema.json")
    return files


def copy_of(source, schema, target):
    """The descriptor with `$schema` first, pointing at the bundle's schemas/."""
    if not source.exists():
        fail(f"{rel(source)} not found (expected for {target} of the bundle)")
    document = load_json(source)
    document.pop("$schema", None)
    if schema == "vm-block.schema.json":
        document = with_block_type(source, document)
    return {"$schema": schema_ref(BUNDLE / target, schema), **document}


def with_block_type(source, document):
    """The block descriptor with the number and the state size of its C definition (VM_BLK_<ID>)."""
    written = sorted({"wire_id", "state_len"} & set(document))
    if written:
        fail(f"{rel(source)}: {', '.join(written)} come from the C definition: remove them")
    numbers, limit = block_numbers()
    lengths, problems = state_lengths()
    own = document.get("integration") != "device"  # else the one block that runs every device type's own commands
    macro = f"VM_BLK_{document['id'].upper()}" if own else DEVICE_OP_BLOCK
    if problems:
        fail("; ".join(problems))
    if macro not in numbers:
        fail(f"{rel(source)}: {macro} is defined by no block (VM_BLOCK_TYPE_DEFINE)")
    if numbers[macro] >= limit:
        fail(f"{rel(source)}: {macro} is {numbers[macro]}, not below VM_BLOCK_TYPES_MAX ({limit})")
    head = {key: document[key] for key in ("schemaVersion", "kind", "id") if key in document}
    return {**head, "wire_id": numbers[macro], "state_len": lengths[macro], **document}


def packages():
    """The packages of packages/, each with the device types it brings."""
    found = []
    for manifest in sorted(PACKAGES_DIR.glob("*/runit-package.json")):
        about = load_json(manifest)
        about.pop("$schema", None)
        found.append({**about, "devices": [load_json(p)["id"] for p in sorted(manifest.parent.glob("device_*.json"))]})
    return found


def guides():
    """{id of a device type: its page, guide.html next to its descriptor}."""
    found = {}
    for path in sources(".html"):
        for device in sorted(path.parent.glob("device_*.json")):
            found[load_json(device)["id"]] = read(path)
    return dict(sorted(found.items()))


def firmware_version():
    """`git describe` of runit-esp, or None without git."""
    try:
        done = subprocess.run(["git", "-C", str(ROOT), "describe", "--tags", "--always", "--dirty"],
                              capture_output=True, text=True, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return None
    return (done.stdout.strip() or None) if done.returncode == 0 else None


def main():
    guard()
    texts = {target: render(copy_of(source, schema, target)) for target, (source, schema) in sorted(plan().items())}
    schemas = sorted(SCHEMAS_DIR.glob("*.schema.json"))
    if not schemas:
        fail(f"no schema in {rel(SCHEMAS_DIR)}")
    texts.update({f"schemas/{path.name}": read(path) for path in schemas})
    texts["common/packages.json"] = render({"packages": packages()})
    texts["common/guides.json"] = render({"guides": guides()})
    texts[MANIFEST] = render({"kind": "bundle", "format": BUNDLE_FORMAT, "firmware": firmware_version()})
    changed = [target for target, text in texts.items() if write_text(BUNDLE / target, text)]
    # Single compact gzip-9 pack (~100 KB) of all descriptors (excluding schemas/ and simulation/: a real board has none) for board flash storage (<= 1.5-2 MB budget)
    # so loading one blob from the board reconstructs the entire app UI and protocol.
    packed_docs = {}
    for target, text in sorted(texts.items()):
        if target.startswith(("schemas/", "simulation/")) or target == MANIFEST:
            continue
        doc = json.loads(text)
        if isinstance(doc, dict):
            doc.pop("$schema", None)
        packed_docs[target] = doc
    for rel_path in sorted(GENERATED_ELSEWHERE):
        p = BUNDLE / rel_path
        if p.exists():
            doc = json.loads(read(p))
            if isinstance(doc, dict):
                doc.pop("$schema", None)
            packed_docs[rel_path] = doc
    pack_bytes = gzip.compress(json.dumps(packed_docs, separators=(",", ":"), sort_keys=True).encode("utf-8"), compresslevel=9, mtime=0)
    pack_path = BUNDLE / COMPACT_PACK
    if not pack_path.exists() or pack_path.read_bytes() != pack_bytes:
        pack_path.parent.mkdir(parents=True, exist_ok=True)
        pack_path.write_bytes(pack_bytes)
        changed.append(COMPACT_PACK)
    keep = set(texts) | GENERATED_ELSEWHERE | {COMPACT_PACK}
    stale = [p for p in sorted(BUNDLE.rglob("*")) if p.is_file() and p.relative_to(BUNDLE).as_posix() not in keep]
    for path in stale:
        path.unlink()
    for folder in sorted((p for p in BUNDLE.rglob("*") if p.is_dir()), key=lambda p: len(p.parts), reverse=True):
        if not any(folder.iterdir()):
            folder.rmdir()
    print(f"{rel(BUNDLE)}: {len(texts)} files + {COMPACT_PACK} ({len(pack_bytes) / 1024:.1f} KB), {len(changed)} changed, {len(stale)} stale removed")


if __name__ == "__main__":
    main()
