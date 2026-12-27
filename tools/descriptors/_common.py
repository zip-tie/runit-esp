"""Paths, options and file helpers shared by the descriptor tools.

Every path is resolved from this file, so the tools run from any working directory, on Linux, macOS and Windows.

Options (each tool accepts them; sync.py passes them on):
  --check         change nothing in the repository: fail when a generated file in git (errors.json) is out of date
  --out DIR       the bundle folder (default: dist/descriptors; or the RUNIT_BUNDLE_OUT environment variable)
  --boards DIR    a folder of board descriptors (board*.json) to validate and add to the bundle (optional)
"""
import argparse
import json
import os
import sys
from functools import lru_cache
from pathlib import Path
from typing import NoReturn

if sys.version_info < (3, 8):
    raise SystemExit("ERROR: Python 3.8 or newer is required")

ROOT = Path(__file__).resolve().parents[2]  # runit-esp
COMPONENTS_DIR = ROOT / "components"
PACKAGES_DIR = ROOT / "packages"  # the devices that come in packages (tools/package)
CONFIG_DIR = ROOT / "config"
SCHEMAS_DIR = ROOT / "schemas"
SIM_DIR = ROOT / "tests" / "qemu" / "components" / "sim_hw" / "descriptors"
SKIP_DIRS = {"build", ".git", "host", "host_test"}


def _options():
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--out")
    parser.add_argument("--boards")
    known, _ = parser.parse_known_args()
    return known


_OPTIONS = _options()
CHECK = _OPTIONS.check
BUNDLE = Path(_OPTIONS.out or os.environ.get("RUNIT_BUNDLE_OUT") or ROOT / "dist" / "descriptors").resolve()
BOARDS_DIR = Path(_OPTIONS.boards).resolve() if _OPTIONS.boards else None


def fail(message) -> NoReturn:
    print(f"ERROR: {message}", file=sys.stderr)
    raise SystemExit(1)


def rel(path):
    """`path` relative to runit-esp with forward slashes (as is when it lies outside)."""
    path = Path(path)
    try:
        return path.resolve().relative_to(ROOT).as_posix()
    except ValueError:
        return path.as_posix()


def schema_ref(out, schema):
    """The `$schema` of a file written to `out`: the path to schemas/<schema> from its folder, or within the bundle."""
    base = SCHEMAS_DIR
    try:
        out.resolve().relative_to(BUNDLE)
        base = BUNDLE / "schemas"
    except ValueError:
        pass
    return Path(os.path.relpath(base / schema, out.resolve().parent)).as_posix()


@lru_cache(maxsize=None)
def sources(*suffixes):
    """Every file under components/ and packages/ with one of the suffixes (build and host output skipped), in a stable order."""
    if not COMPONENTS_DIR.is_dir():
        fail(f"{COMPONENTS_DIR} not found")
    return tuple(sorted(
        (p for folder in (COMPONENTS_DIR, PACKAGES_DIR) for p in folder.rglob("*")
         if p.is_file() and p.suffix in suffixes and not SKIP_DIRS & set(p.relative_to(folder).parts)),
        key=lambda p: p.relative_to(ROOT).as_posix(),
    ))


def sim_sources():
    """The descriptors of the simulated hardware (sim_*.json), in a stable order."""
    return tuple(sorted([*SIM_DIR.glob("sim_*.json"), *PACKAGES_DIR.glob("*/sim_*.json")]))


@lru_cache(maxsize=None)
def read(path):
    """The text of a UTF-8 file with LF line endings (a BOM is dropped)."""
    try:
        return Path(path).read_text(encoding="utf-8-sig").replace("\r\n", "\n")
    except UnicodeDecodeError as error:
        fail(f"{rel(path)} is not UTF-8: {error}")


def load_json(path):
    try:
        return json.loads(read(path))
    except json.JSONDecodeError as error:
        fail(f"{rel(path)}:{error.lineno}:{error.colno}: invalid JSON: {error.msg}")


def render(document):
    return json.dumps(document, indent=2, ensure_ascii=False) + "\n"


def write_text(out, text):
    """Makes `out` hold `text` (UTF-8, LF). True when it changed."""
    out = Path(out)
    if out.exists() and read(out) == text:
        return False
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(text, encoding="utf-8", newline="\n")
    read.cache_clear()
    return True


def in_repo(out):
    """True when `out` is a file kept in git (inside runit-esp, outside the bundle)."""
    out = Path(out).resolve()
    try:
        out.relative_to(BUNDLE)
        return False
    except ValueError:
        pass
    try:
        out.relative_to(ROOT)
        return True
    except ValueError:
        return False


def publish(out, document, script):
    """Writes `document` to `out` as JSON. With --check a file kept in git is only compared, and a stale one fails."""
    text = render(document)
    if CHECK and in_repo(out):
        if not out.exists() or read(out) != text:
            fail(f"{rel(out)} is out of date: run tools/descriptors/sync.py (or {script})")
        print(f"{rel(out)} is up to date")
        return
    print(f"wrote {rel(out)}" if write_text(out, text) else f"{rel(out)} is up to date")
