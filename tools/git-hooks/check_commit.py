#!/usr/bin/env python3
"""Pre-commit checks for runit-esp:
1. Block direct non-merge commits on `main` (use `dev` / feature branches off `dev`).
2. Enforce FIRST rules on added lines in `host_test/` (no sleep / vTaskDelay / raw threads).
3. Enforce chip/virtual driver isolation (no freertos / utils / esp_* / kconfig in chips & virtual).
4. Run `tools/descriptors/sync.py --check` when descriptors, schemas, errors, enums or Kconfig changed, and only its
   comparison of the descriptors with the C op tables (crosscheck.py) when other C code changed.
5. Run the tests of the descriptor tools (`tests/tools`) when they changed.
6. Run `tests/host/run.py` for any changed component that has a `host_test/` suite.
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def run(cmd: list[str], *, capture: bool = False) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=ROOT,
        text=True,
        capture_output=capture,
        encoding="utf-8",
        errors="replace",
    )


def git_out(*args: str) -> str:
    res = run(["git", *args], capture=True)
    return res.stdout.strip() if res.returncode == 0 else ""


def check_branch() -> list[str]:
    branch = git_out("symbolic-ref", "--short", "HEAD")
    if branch != "main":
        return []
    # Allow release merges (e.g. `git merge dev` into `main`).
    merge_check = run(["git", "rev-parse", "-q", "--verify", "MERGE_HEAD"], capture=True)
    if merge_check.returncode == 0:
        return []
    return [
        "Direct commits to 'main' are blocked. Branch off 'dev' (e.g. feature/<name>, fix/<name>) "
        "and merge into 'dev'. (Release merges into 'main' are allowed.)"
    ]


def staged_files() -> list[str]:
    out = git_out("diff", "--cached", "--name-only", "--diff-filter=ACMR")
    return [line.replace("\\", "/") for line in out.splitlines() if line.strip()]


def added_lines(path: str) -> list[tuple[int, str]]:
    res = run(["git", "diff", "--cached", "-U0", "--", path], capture=True)
    results: list[tuple[int, str]] = []
    line_no = 0
    for raw in res.stdout.splitlines():
        if raw.startswith("@@"):
            m = re.search(r"\+(\d+)", raw)
            if m:
                line_no = int(m.group(1))
        elif raw.startswith("+") and not raw.startswith("+++"):
            results.append((line_no, raw[1:]))
            line_no += 1
    return results


FIRST_FORBIDDEN = re.compile(r"\b(vTaskDelay|vTaskDelayUntil|sleep|usleep|nanosleep|Sleep|pthread_create)\s*\(")
DRIVER_FORBIDDEN = re.compile(r'#\s*include\s+[<"](freertos/|esp_|utils\.h|kconfig/|driver/|soc/|hal/)')


def check_staged_content(files: list[str]) -> list[str]:
    errors: list[str] = []
    for f in files:
        if not f.endswith((".c", ".h")):
            continue
        lines = added_lines(f)
        if not lines:
            continue

        # FIRST unit tests: no real sleeps or manual threads in host_test/
        if "/host_test/" in f and not f.endswith("fake_board_time.c"):
            for ln, text in lines:
                code = text.split("//", 1)[0]
                if "first-ok" in text:
                    continue
                m = FIRST_FORBIDDEN.search(code)
                if m:
                    errors.append(
                        f"{f}:{ln}: forbidden call '{m.group(1)}()' in unit test "
                        "(use host_idle()/host_ms(); add '// first-ok' if intentional)"
                    )

        # Chip & virtual driver isolation (excluding device_testdev)
        if (
            f.startswith(("components/devices/chips/", "components/devices/virtual/", "packages/"))
            and "/device_testdev/" not in f
            and "/host_test/" not in f
        ):
            for ln, text in lines:
                m = DRIVER_FORBIDDEN.search(text)
                if m:
                    errors.append(
                        f"{f}:{ln}: forbidden include '{m.group(1)}' in chip/virtual driver "
                        "(use contracts and core/ wrappers like board_time, board_mem, errors.h)"
                    )

    return errors


def needs_descriptor_sync(files: list[str]) -> bool:
    for f in files:
        if f.startswith(("schemas/", "tools/descriptors/", "tests/qemu/components/sim_hw/descriptors/")) or f == "config/runit.config":
            return True
        if f.endswith(("Kconfig.runit", ".json", "guide.html")) and f.startswith(("components/", "packages/")):
            return True
        if f.endswith("_errors.h") or f.endswith("_id.h"):
            return True
        if f.endswith((".h", ".c")) and f.startswith("components/"):
            for _, text in added_lines(f):
                if "//#ref-" in text or "MODULE_ID_DECLARE" in text or "#@limit" in text:
                    return True
    return False


def needs_crosscheck(files: list[str]) -> bool:
    """Any firmware source: a struct, a table's row or a handler may be what a descriptor describes."""
    return any(f.startswith(("components/", "packages/")) and f.endswith((".h", ".c")) and "/host_test/" not in f for f in files)


def affected_host_suites(files: list[str]) -> list[str]:
    suites: set[str] = set()
    for f in files:
        if f.startswith("tests/host/"):
            suites.add("host")
            continue
        if not f.startswith(("components/", "packages/")):
            continue
        p = ROOT / f
        cur = p.parent
        while cur != ROOT:
            if (cur / "host_test" / "host_test.json").is_file():
                suites.add(cur.name)
                break
            cur = cur.parent
    return sorted(suites)


def main() -> int:
    errors = check_branch()
    files = staged_files()
    if not files:
        if errors:
            for e in errors:
                print(f"[pre-commit] ERROR: {e}", file=sys.stderr)
            return 1
        return 0

    errors.extend(check_staged_content(files))
    if errors:
        for e in errors:
            print(f"[pre-commit] ERROR: {e}", file=sys.stderr)
        return 1

    branch = git_out("symbolic-ref", "--short", "HEAD")
    task_checker = ROOT.parent / "tools" / "check-tasks.mjs"
    if branch and task_checker.is_file():
        res = run(["node", str(task_checker), "--branch", branch])
        if res.returncode != 0:
            return res.returncode

    if needs_descriptor_sync(files):
        print("[pre-commit] Running descriptor check (tools/descriptors/sync.py --check)...")
        res = run([sys.executable, str(ROOT / "tools" / "descriptors" / "sync.py"), "--check"])
        if res.returncode != 0:
            print(
                "[pre-commit] ERROR: Descriptors or errors.json are out of date. "
                "Run tools/descriptors/sync.ps1 (or sync.sh) and stage updated files.",
                file=sys.stderr,
            )
            return res.returncode
    elif needs_crosscheck(files):
        print("[pre-commit] Comparing the descriptors with the C op tables (tools/descriptors/crosscheck.py)...")
        res = run([sys.executable, str(ROOT / "tools" / "descriptors" / "crosscheck.py")])
        if res.returncode != 0:
            print("[pre-commit] ERROR: A descriptor and the C code differ: change both together.", file=sys.stderr)
            return res.returncode

    if any(f.startswith(("tools/descriptors/", "tools/package/", "tests/tools/")) for f in files):
        print("[pre-commit] Running the tests of the tools (tests/tools)...")
        res = run([sys.executable, "-m", "unittest", "discover", "-s", str(ROOT / "tests" / "tools")])
        if res.returncode != 0:
            print("[pre-commit] ERROR: Tool tests failed.", file=sys.stderr)
            return res.returncode

    suites = affected_host_suites(files)
    if suites:
        print(f"[pre-commit] Running affected host test suites: {', '.join(suites)}...")
        res = run([sys.executable, str(ROOT / "tests" / "host" / "run.py"), *suites])
        if res.returncode != 0:
            print("[pre-commit] ERROR: Host unit tests failed.", file=sys.stderr)
            return res.returncode

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
