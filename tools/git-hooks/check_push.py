#!/usr/bin/env python3
"""Pre-push checks for runit-esp:
1. Validate descriptors and errors.json (`tools/descriptors/sync.py --check`).
2. Run the full host test suite (`tests/host/run.py`).
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def find_sync_python() -> str:
    venv_win = ROOT / ".venv" / "Scripts" / "python.exe"
    venv_nix = ROOT / ".venv" / "bin" / "python"
    if venv_win.is_file():
        return str(venv_win)
    if venv_nix.is_file():
        return str(venv_nix)
    return sys.executable


def main() -> int:
    print("[pre-push] Checking descriptors...")
    res = subprocess.run(
        [find_sync_python(), str(ROOT / "tools" / "descriptors" / "sync.py"), "--check"],
        cwd=ROOT,
    )
    if res.returncode != 0:
        print("[pre-push] ERROR: Descriptor check failed.", file=sys.stderr)
        return res.returncode

    print("[pre-push] Running full host test suite...")
    res = subprocess.run([sys.executable, str(ROOT / "tests" / "host" / "run.py")], cwd=ROOT)
    if res.returncode != 0:
        print("[pre-push] ERROR: Host tests failed.", file=sys.stderr)
        return res.returncode

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
