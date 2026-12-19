#!/usr/bin/env python3
"""Cross-platform (Windows & Linux/macOS) clang-tidy runner for runit-esp.

Usage:
  python tools/tidy.py [file1.c file2.c ...]     # check specific files (default: git-modified .c files)
  python tools/tidy.py --host [file.c ...]       # use build_host/compile_commands.json instead of build/
"""
from __future__ import annotations

import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

GCC_ONLY_FLAGS = {
    "-mlongcalls",
    "-mdisable-hardware-atomics",
    "-mno-target-align",
    "-fno-shrink-wrap",
    "-fstrict-volatile-bitfields",
    "-fno-tree-switch-conversion",
    "-fzero-init-padding-bits=all",
    "-fno-malloc-dce",
}


def find_clang_tidy() -> str:
    env = os.environ.get("RUNIT_CLANG_TIDY")
    if env:
        return env
    exe = "clang-tidy.exe" if os.name == "nt" else "clang-tidy"
    roots = [
        os.environ.get("IDF_TOOLS_PATH"),
        r"C:\Espressif\tools" if os.name == "nt" else str(Path.home() / ".espressif" / "tools"),
    ]
    for r in roots:
        if not r:
            continue
        base = Path(r) / "esp-clang"
        if base.is_dir():
            for ver in sorted(base.iterdir(), reverse=True):
                cand = ver / "esp-clang" / "bin" / exe
                if cand.is_file():
                    return str(cand)
    found = shutil.which(exe)
    if found:
        return found
    sys.exit("[tidy] ERROR: clang-tidy not found (install ESP-IDF esp-clang or set RUNIT_CLANG_TIDY).")


def query_system_includes(compiler: str, extra_flags: list[str]) -> list[str]:
    """Queries the cross/host GCC compiler for its built-in #include <...> search paths."""
    null_dev = "NUL" if os.name == "nt" else "/dev/null"
    try:
        res = subprocess.run(
            [compiler, *extra_flags, "-E", "-Wp,-v", "-xc", null_dev],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except OSError:
        return []
    includes: list[str] = []
    collecting = False
    for line in res.stderr.splitlines():
        if "#include <...> search starts here:" in line:
            collecting = True
            continue
        if collecting:
            if line.startswith("End of search list."):
                break
            p = line.strip()
            if p and Path(p).is_dir():
                includes.append(str(Path(p).resolve()))
    return includes


def expand_response_files(tokens: list[str], cwd: Path) -> list[str]:
    out: list[str] = []
    for tok in tokens:
        if tok.startswith("@"):
            rsp = Path(tok[1:].strip('"'))
            if not rsp.is_absolute():
                rsp = cwd / rsp
            if rsp.is_file():
                out.extend(shlex.split(rsp.read_text(encoding="utf-8", errors="replace"), posix=True))
                continue
        out.append(tok)
    return out


def prepare_compile_db(build_dir: Path) -> Path:
    src_db = build_dir / "compile_commands.json"
    if not src_db.is_file():
        sys.exit(f"[tidy] ERROR: {src_db} not found. Build firmware or run host tests first.")
    entries = json.loads(src_db.read_text(encoding="utf-8"))
    sys_inc_cache: dict[str, list[str]] = {}
    filtered = []
    for entry in entries:
        cwd = Path(entry["directory"])
        raw_cmd = entry.get("command")
        tokens = entry.get("arguments") or shlex.split(raw_cmd, posix=(os.name != "nt"))
        tokens = [t.strip('"') for t in tokens]
        compiler = tokens[0]
        tokens = expand_response_files(tokens, cwd)
        specs_flags = [t for t in tokens[1:] if t.startswith("-specs=")]
        cache_key = (compiler, tuple(specs_flags))
        if cache_key not in sys_inc_cache:
            sys_inc_cache[cache_key] = query_system_includes(compiler, specs_flags)
        new_args = [compiler]
        for t in tokens[1:]:
            if t in GCC_ONLY_FLAGS or t.startswith("-specs="):
                continue
            new_args.append(t)
        for inc in sys_inc_cache[cache_key]:
            new_args.extend(["-isystem", inc])
        new_args.extend([
            "-Wno-unknown-warning-option",
            "-Wno-unused-command-line-argument",
            "-Wno-implicit-function-declaration",
        ])
        filtered.append({
            "directory": entry["directory"],
            "file": entry["file"],
            "arguments": new_args,
        })
    out_dir = build_dir / ".clang_tidy"
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "compile_commands.json").write_text(json.dumps(filtered), encoding="utf-8")
    return out_dir


def changed_c_files() -> list[str]:
    res = subprocess.run(
        ["git", "status", "--porcelain"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    files: list[str] = []
    for line in res.stdout.splitlines():
        if len(line) < 4:
            continue
        status = line[:2]
        if "D" in status:
            continue
        path = line[3:].split(" -> ")[-1].strip().replace("\\", "/")
        if path.endswith(".c") and path.startswith(("components/", "main/")) and "/host_test/" not in path:
            files.append(str((ROOT / path).resolve()))
    return files


def main() -> int:
    args = sys.argv[1:]
    use_host = False
    if "--host" in args:
        use_host = True
        args = [a for a in args if a != "--host"]

    files = [str((ROOT / a).resolve()) if not Path(a).is_absolute() else a for a in args]
    if not files:
        files = changed_c_files()
    if not files:
        print("[tidy] No modified .c files to check.")
        return 0

    tidy = find_clang_tidy()
    build_dir = ROOT / ("build_host" if use_host else "build")
    db_dir = prepare_compile_db(build_dir)

    rc = 0
    for f in files:
        rel = os.path.relpath(f, ROOT).replace("\\", "/")
        print(f"[tidy] {rel}")
        res = subprocess.run([tidy, "--quiet", "-p", str(db_dir), f], cwd=ROOT)
        if res.returncode != 0:
            rc = res.returncode
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
