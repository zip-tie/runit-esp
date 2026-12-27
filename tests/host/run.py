#!/usr/bin/env python3
"""Builds and runs the firmware's host tests (tests/README.md, tests/host/README.md).

    python tests/host/run.py                  # every suite, every variant
    python tests/host/run.py timer errors     # the suites named (a suite is its component's folder name)
    python tests/host/run.py -k wrap          # only tests whose name contains "wrap"
    python tests/host/run.py --list           # the suites, their variants and tests, without building

A suite is a component's host_test/ folder with a host_test.json, or tests/host/host_test/ (the harness's own, named
"host"). Every test file of a suite is one executable: its tests run in order, in one boot of the code under test.
Objects are kept in build_host/ and rebuilt only when a source, a header it includes or a flag changes.

Needs gcc (MinGW-w64 with posix threads on Windows) and Python 3.9 or later. Exit code 0 when every test passed.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

HOST = Path(__file__).resolve().parent
ESP = HOST.parent.parent
BUILD = ESP / "build_host"
VENDOR = HOST / "vendor"

DEFAULT_TARGET = "esp32s3"

# The firmware's warnings (ESP-IDF's and the project's, as in build/compile_commands.json), and the host's own needs.
WARN_FLAGS = [
    "-std=gnu23", "-Wall", "-Wextra", "-Werror",
    "-Wno-error=unused-function", "-Wno-error=unused-variable", "-Wno-error=unused-but-set-variable",
    "-Wno-error=deprecated-declarations", "-Wno-error=extra", "-Wno-unused-parameter", "-Wno-sign-compare",
    "-Wno-enum-conversion", "-Wno-old-style-declaration", "-D_GNU_SOURCE",
]
# UNITY_SUPPORT_64: the firmware's times are 64-bit, and Unity leaves 64-bit asserts out by itself with 4-byte pointers.
HOST_FLAGS = ["-pthread", "-g", "-Og", "-fno-omit-frame-pointer", "-DUNITY_SKIP_DEFAULT_RUNNER", "-DUNITY_SUPPORT_64"]
if os.name == "nt":
    # Newlib (ESP-IDF) and glibc define __always_inline and __packed in <sys/cdefs.h>; MinGW does not.
    HOST_FLAGS += ["-D__always_inline=inline __attribute__((__always_inline__))", "-D__packed=__attribute__((__packed__))"]
# Vendored code keeps its own style: only errors stop it, its warnings are not ours to fix.
VENDOR_FLAGS = ["-std=gnu23", "-D_GNU_SOURCE", "-w"]

TEST_RE = re.compile(r"^void\s+(test_\w+)\s*\(\s*void\s*\)", re.M)
HOOK_RE = re.compile(r"^void\s+(setUp|tearDown)\s*\(\s*void\s*\)", re.M)
SUMMARY_RE = re.compile(r"^(\d+) Tests (\d+) Failures (\d+) Ignored", re.M)
LINE_RE = re.compile(r"^[^\n]*:\d+:test_\w+:(PASS|FAIL|IGNORE)", re.M)
CONFIG_RE = re.compile(r"^\s*(?:menu)?config\s+(\w+)\s*$", re.M)
TYPE_RE = re.compile(r"^\s*(bool|int|hex|string)\b", re.M)

EXE = ".exe" if os.name == "nt" else ""


# ---- suites -------------------------------------------------------------------------------------------------------

@dataclass
class Variant:
    name: str
    target: str
    defines: dict
    cflags: list
    config: dict = field(default_factory=dict)  # runit.config options set otherwise: name -> value as in the file


@dataclass
class Suite:
    name: str
    root: Path               # the component's folder (the harness's folder for "host")
    dir: Path                # its host_test/ folder
    sources: list            # firmware sources, from root
    includes: list           # include folders, from root
    deps: list               # other suites whose sources and includes it builds with
    support: list            # fakes and helpers, from dir
    tests: list              # test files, from dir
    timeout: float = 0       # seconds an executable of it needs at least, over --timeout ("timeout"; 0: none)
    slow: list = field(default_factory=list)  # test files not run with --sanitize or --coverage ("slow")
    variants: list = field(default_factory=list)


def fail(msg):
    print(f"run.py: {msg}", file=sys.stderr)
    sys.exit(2)


def load_suite(manifest: Path) -> Suite:
    try:
        m = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        fail(f"{manifest}: {e}")
    known = {"sources", "includes", "deps", "support", "tests", "defines", "cflags", "target", "variants", "config",
             "timeout", "slow"}
    unknown = set(m) - known
    if unknown:
        fail(f"{manifest}: unknown keys {sorted(unknown)}")
    dir = manifest.parent
    root = dir.parent
    name = "host" if dir == HOST / "host_test" else root.name
    tests = m.get("tests")
    if tests is None:
        tests = sorted(p.name for p in dir.glob("test_*.c"))
    base = Variant("default", m.get("target", DEFAULT_TARGET), dict(m.get("defines", {})), list(m.get("cflags", [])),
                   dict(m.get("config", {})))
    suite = Suite(name, root, dir, m.get("sources", []), m.get("includes", []), m.get("deps", []),
                  m.get("support", []), tests)
    timeout = m.get("timeout", 0)
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or timeout < 0:
        fail(f"{manifest}: timeout is seconds, a number of 0 or more")
    suite.timeout = float(timeout)
    slow = m.get("slow", [])
    if not isinstance(slow, list) or any(t not in tests for t in slow):
        fail(f"{manifest}: slow is a list of the suite's test files")
    suite.slow = slow
    variants = m.get("variants") or {}
    if not variants:
        suite.variants = [base]
    for vname, v in variants.items():
        defines = dict(base.defines)
        defines.update(v.get("defines", {}))
        config = dict(base.config)
        config.update(v.get("config", {}))
        suite.variants.append(Variant(vname, v.get("target", base.target), defines, base.cflags + v.get("cflags", []),
                                      config))
    options = kconfig_options()
    for v in suite.variants:
        if not (ESP / "config" / f"sdkconfig.{v.target}").exists():
            fail(f"{manifest}: no config/sdkconfig.{v.target}")
        for name, value in v.config.items():
            if name not in options:
                fail(f"{manifest}: config {name} is no option of a Kconfig.runit")
            if not isinstance(value, str):
                fail(f"{manifest}: config {name}: give the value as runit.config has it, as a string (\"y\", \"4\")")
    return suite


def discover() -> dict:
    manifests = [m for folder in ("components", "packages")
                 for m in sorted((ESP / folder).glob("**/host_test/host_test.json"))]
    own = HOST / "host_test" / "host_test.json"
    if own.exists():
        manifests.insert(0, own)
    suites = {}
    for path in manifests:
        s = load_suite(path)
        if s.name in suites:
            fail(f"two suites named {s.name}: {suites[s.name].dir} and {s.dir}")
        suites[s.name] = s
    return suites


def with_deps(suites: dict, suite: Suite) -> list:
    """The suite and every suite it depends on, each once, deepest first."""
    out, seen = [], set()

    def visit(s, path):
        if s.name in path:
            fail(f"dependency cycle: {' -> '.join(path + [s.name])}")
        if s.name in seen:
            return
        for d in s.deps:
            if d not in suites:
                fail(f"suite {s.name}: unknown dependency {d}")
            visit(suites[d], path + [s.name])
        seen.add(s.name)
        out.append(s)

    visit(suite, [])
    return out


def test_names(path: Path) -> list:
    return TEST_RE.findall(path.read_text(encoding="utf-8"))


# ---- configuration ------------------------------------------------------------------------------------------------

def write_if_changed(path: Path, text: str):
    if path.exists() and path.read_text(encoding="utf-8") == text:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def read_config(path: Path) -> dict:
    """CONFIG_X=value lines; "# CONFIG_X is not set" gives None."""
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        m = re.match(r"^# (CONFIG_\w+) is not set$", line)
        if m:
            values[m.group(1)] = None
            continue
        if line.startswith("CONFIG_") and "=" in line:
            k, v = line.split("=", 1)
            values[k] = v
    return values


def gen_sdkconfig(target: str) -> str:
    """sdkconfig.h as ESP-IDF makes it: a bool that is set is 1, one that is not set is not defined."""
    out = ["#pragma once", f"/* Made by tests/host/run.py from config/sdkconfig.{target}. */"]
    for k, v in read_config(ESP / "config" / f"sdkconfig.{target}").items():
        if v is None:
            continue
        out.append(f"#define {k} {'1' if v == 'y' else v}")
    return "\n".join(out) + "\n"


def kconfig_options() -> set:
    """The CONFIG_ names of every Kconfig.runit."""
    names = set()
    for kc in sorted((ESP / "components").glob("**/Kconfig.runit")):
        names.update("CONFIG_" + n for n in CONFIG_RE.findall(kc.read_text(encoding="utf-8")))
    return names


def gen_kconfig(overrides: dict) -> dict:
    """kconfig/<folder>.h for every Kconfig.runit, as tools/runit_config.py makes them: a bool is always 1 or 0.
    `overrides` (a variant's "config") sets options otherwise than runit.config: "y" or "n" for a bool."""
    values = read_config(ESP / "config" / "runit.config")
    values.update(overrides)
    headers = {}
    for kc in sorted((ESP / "components").glob("**/Kconfig.runit")):
        text = kc.read_text(encoding="utf-8")
        lines = [f"#pragma once", f"/* The options of {kc.parent.name}: made by tests/host/run.py from runit.config. */"]
        blocks = re.split(r"(?=^\s*(?:menu)?config\s+\w+\s*$)", text, flags=re.M)
        for block in blocks:
            m = CONFIG_RE.match(block)
            if not m:
                continue
            name = "CONFIG_" + m.group(1)
            t = TYPE_RE.search(block)
            kind = t.group(1) if t else "bool"
            v = values.get(name)
            if kind == "bool":
                v = "1" if v == "y" else "0"
            elif v is None:
                continue  # an option not in runit.config: its header lacks it, as a build would
            lines.append(f"#define {name} {v}")
        headers[kc.parent.name] = "\n".join(lines) + "\n"
    return headers


SURROUND_RE = re.compile(r"\bSURROUND\((\w+)\)")


def gen_linker_sets() -> str:
    """A GNU ld script with each linker set's `_<set>_start` and `_<set>_end` (linker_set.h), as the ESP-IDF fragments
    (components/**/*.lf, SURROUND) define them. PE/COFF (MinGW) needs none: there the sets are sorted by section name."""
    sets = sorted({m for lf in (ESP / "components").glob("**/*.lf")
                   for m in SURROUND_RE.findall(lf.read_text(encoding="utf-8"))})
    out = ["/* Made by tests/host/run.py from the SURROUND of the components' linker fragments. */", "SECTIONS", "{"]
    for s in sets:
        out.append(f"  .{s} : {{ _{s}_start = .; KEEP(*(.{s})) _{s}_end = .; }}")
    out += ["}", "INSERT AFTER .rodata;"]
    return "\n".join(out) + "\n"


# ---- building -----------------------------------------------------------------------------------------------------

@dataclass
class Build:
    cc: str
    mode_flags: list
    jobs: int
    verbose: bool
    compile_db: dict = field(default_factory=dict)  # source -> its flags, from the first variant that built it


def write_compile_db(b: Build):
    """build_host/compile_commands.json, for clangd in the tests and the suites (.clangd). A run of some suites keeps
    the entries of the others."""
    path = BUILD / "compile_commands.json"
    entries = {}
    try:
        entries = {e["file"]: e for e in json.loads(path.read_text(encoding="utf-8")) if Path(e["file"]).exists()}
    except (OSError, ValueError, KeyError, TypeError):
        pass
    cc = shutil.which(b.cc) or b.cc
    for src, flags in b.compile_db.items():
        entries[src] = {"directory": str(ESP), "file": src, "arguments": [cc, "-c", src] + flags}
    write_if_changed(path, json.dumps([entries[k] for k in sorted(entries)], indent=1) + "\n")


def flags_key(*parts) -> str:
    return hashlib.sha1(json.dumps(parts, sort_keys=True).encode()).hexdigest()[:10]


def define_flags(defines: dict) -> list:
    out = []
    for k, v in defines.items():
        if v is None:
            out.append(f"-U{k}")
        elif v is True or v == "":
            out.append(f"-D{k}")
        else:
            out.append(f"-D{k}={v}")
    return out


def up_to_date(obj: Path, dep: Path, cmd_file: Path, cmd: str) -> bool:
    if not obj.exists() or not dep.exists() or not cmd_file.exists():
        return False
    if cmd_file.read_text(encoding="utf-8") != cmd:
        return False
    t = obj.stat().st_mtime
    text = dep.read_text(encoding="utf-8").replace("\\\n", " ")
    # The target ends at a colon and a space: a Windows path has a colon too ("C:\..."), but no space after it.
    parts = re.split(r":\s", text, maxsplit=1)
    if len(parts) != 2:
        return False
    files = parts[1]
    for f in re.split(r"(?<!\\)\s+", files.strip()):
        f = f.replace("\\ ", " ")
        if not f:
            continue
        try:
            if Path(f).stat().st_mtime > t:
                return False
        except OSError:
            return False
    return True


def compile_one(b: Build, src: Path, obj: Path, flags: list):
    dep = obj.with_suffix(".d")
    cmd_file = obj.with_suffix(".cmd")
    args = [b.cc, "-c", str(src), "-o", str(obj), "-MMD", "-MF", str(dep)] + flags
    cmd = "\n".join(args)
    if up_to_date(obj, dep, cmd_file, cmd):
        return None
    obj.parent.mkdir(parents=True, exist_ok=True)
    if b.verbose:
        print(" ".join(args))
    r = subprocess.run(args, capture_output=True, text=True, errors="replace")
    if r.returncode != 0:
        for p in (obj, cmd_file):
            p.unlink(missing_ok=True)
        return f"{src}:\n{r.stdout}{r.stderr}"
    cmd_file.write_text(cmd, encoding="utf-8")
    if r.stderr.strip():
        print(r.stderr, end="")
    return None


def obj_path(objdir: Path, src: Path) -> Path:
    try:
        rel = src.resolve().relative_to(ESP)
    except ValueError:
        rel = Path("_ext") / src.name
    return objdir / rel.with_suffix(".o")


def gen_runner(test_file: Path, out: Path):
    text = test_file.read_text(encoding="utf-8")
    tests = [(m.group(1), text.count("\n", 0, m.start()) + 1) for m in TEST_RE.finditer(text)]
    hooks = set(HOOK_RE.findall(text))
    lines = [
        "/* Made by tests/host/run.py: runs the tests of one file, each between host_reset and host_verify. */",
        '#include <string.h>',
        '#include "host_test.h"',
        "",
    ]
    for name, _ in tests:
        lines.append(f"void {name}(void);")
    for hook in ("setUp", "tearDown"):
        lines.append(f"void {hook}(void);" if hook in hooks else f"void {hook}(void) {{}}")
    lines += [
        "",
        "static const struct {",
        "  const char* name;",
        "  void (*fn)(void);",
        "  int line;",
        "} s_tests[] = {",
    ]
    for name, line in tests:
        lines.append(f'    {{"{name}", {name}, {line}}},')
    if not tests:
        lines.append("    {NULL, NULL, 0},")
    path = test_file.resolve().relative_to(ESP).as_posix()
    lines += [
        "};",
        "",
        "static bool selected(const char* name, int argc, char** argv) {",
        "  if (argc < 2) {",
        "    return true;",
        "  }",
        "  for (int i = 1; i < argc; i++) {",
        "    if (strstr(name, argv[i]) != NULL) {",
        "      return true;",
        "    }",
        "  }",
        "  return false;",
        "}",
        "",
        "int main(int argc, char** argv) {",
        f'  UnityBegin("{path}");',
        "  for (size_t i = 0; i < sizeof s_tests / sizeof s_tests[0]; i++) {",
        "    if (s_tests[i].fn == NULL || !selected(s_tests[i].name, argc, argv)) {",
        "      continue;",
        "    }",
        "    Unity.CurrentTestName = s_tests[i].name;",
        "    Unity.CurrentTestLineNumber = (UNITY_LINE_TYPE)s_tests[i].line;",
        "    Unity.NumberOfTests++;",
        "    UNITY_CLR_DETAILS();",
        "    UNITY_EXEC_TIME_START();",
        "    if (TEST_PROTECT()) {",
        "      host_reset();",
        "      setUp();",
        "      s_tests[i].fn();",
        "    }",
        "    if (TEST_PROTECT()) {",
        "      tearDown();",
        "      host_verify();",
        "    }",
        "    UNITY_EXEC_TIME_STOP();",
        "    UnityConcludeTest();",
        "  }",
        "  return UnityEnd();",
        "}",
    ]
    write_if_changed(out, "\n".join(lines) + "\n")


@dataclass
class Exe:
    suite: str
    variant: str
    test_file: Path
    path: Path


def headers_in(dirs: list) -> list:
    """Every header under the folders, by its path: a header added in front of another one (a fake of a system or a
    firmware header) leaves the objects' dependency files naming the one it hides, so a new set means a new build."""
    return sorted({str(h) for d in dirs if d.is_dir() for h in d.rglob("*.h")})


def build_variant(b: Build, suites: dict, suite: Suite, v: Variant, pool) -> tuple:
    """Builds every test file of one variant. Returns (executables, errors)."""
    key = flags_key(v.target, v.defines, v.cflags, v.config, b.mode_flags, b.cc, headers_in([HOST / "include"]))
    base = BUILD / key
    cfg = base / "cfg"
    write_if_changed(cfg / "sdkconfig.h", gen_sdkconfig(v.target))
    for name, text in gen_kconfig(v.config).items():
        write_if_changed(cfg / "kconfig" / f"{name}.h", text)

    chain = with_deps(suites, suite)
    vendor_inc = [VENDOR / "fake-freertos" / "freertos", VENDOR / "unity"]
    includes = [cfg, HOST / "include"]
    for s in chain:
        includes += [s.root / i for i in s.includes]
    # The suite's own host_test/ first, then its dependencies', whose fakes come with their sources (below).
    includes += [suite.dir] + [s.dir for s in reversed(chain) if s is not suite]
    common = b.mode_flags + define_flags(v.defines) + v.cflags
    ours = WARN_FLAGS + HOST_FLAGS + common + [f"-I{p}" for p in includes + vendor_inc]
    # The harness and the vendored code see no suite's folders: one build of them serves every suite of a variant.
    base_inc = [f"-I{p}" for p in [cfg, HOST / "include"] + vendor_inc]
    harness_flags = WARN_FLAGS + HOST_FLAGS + common + base_inc + [f"-I{HOST / 'src'}"]
    vendor = VENDOR_FLAGS + HOST_FLAGS + common + base_inc

    # The suite's own objects are its own: another suite builds the same source with other include folders, and one
    # object (and its coverage data) per build keeps both up to date.
    objdir = base / "obj"
    suite_objdir = base / "suites" / suite.name
    stamp = suite_objdir / "headers.json"
    headers = json.dumps(headers_in(includes), indent=0) + "\n"
    if stamp.exists() and stamp.read_text(encoding="utf-8") != headers:
        shutil.rmtree(suite_objdir)
    write_if_changed(stamp, headers)
    jobs = []  # (src, obj, flags)
    for src in sorted((HOST / "src").glob("*.c")):
        jobs.append((src, obj_path(objdir, src), harness_flags))
    for src in sorted((VENDOR / "fake-freertos" / "stubs").glob("*.c")) + [VENDOR / "unity" / "unity.c"]:
        jobs.append((src, obj_path(objdir, src), vendor))
    for s in chain:
        for rel in s.sources:
            src = s.root / rel
            if not src.exists():
                return [], [f"suite {s.name}: no source {src}"]
            jobs.append((src, obj_path(suite_objdir, src), ours))
    # A dependency's fakes stand in for what its sources need, so they come with them.
    for s in chain:
        for rel in s.support:
            src = s.dir / rel
            if not src.exists():
                return [], [f"suite {s.name}: no support file {src}"]
            jobs.append((src, obj_path(suite_objdir, src), ours))
    shared = [j[1] for j in jobs]

    exe_dir = BUILD / "bin" / suite.name / v.name
    exes = []
    for rel in suite.tests:
        test = suite.dir / rel
        if not test.exists():
            return [], [f"suite {suite.name}: no test file {test}"]
        runner = base / "runners" / suite.name / (test.stem + "_runner.c")
        gen_runner(test, runner)
        t_obj = obj_path(suite_objdir, test)
        r_obj = base / "runners" / suite.name / (test.stem + "_runner.o")
        jobs.append((test, t_obj, ours))
        jobs.append((runner, r_obj, ours))
        exes.append((Exe(suite.name, v.name, test, exe_dir / (test.stem + EXE)), [t_obj, r_obj]))

    # The same object can be listed twice (a dependency's source): compile it once.
    unique = {}
    for src, obj, flags in jobs:
        unique.setdefault(obj, (src, obj, flags))
        b.compile_db.setdefault(str(src.resolve()), flags)
    errors = [e for e in pool.map(lambda j: compile_one(b, *j), unique.values()) if e]
    if errors:
        return [], errors

    link_flags = ["-pthread"] + [f for f in b.mode_flags if f.startswith(("-m", "--coverage", "-fsanitize"))]
    if os.name != "nt":
        script = base / "linker_sets.ld"
        write_if_changed(script, gen_linker_sets())
        link_flags.append(f"-Wl,-T,{script}")
    out = []
    shared_unique = list(dict.fromkeys(shared))
    for exe, objs in exes:
        exe.path.parent.mkdir(parents=True, exist_ok=True)
        args = [b.cc, "-o", str(exe.path)] + [str(o) for o in objs + shared_unique] + link_flags
        if b.verbose:
            print(" ".join(args))
        r = subprocess.run(args, capture_output=True, text=True, errors="replace")
        if r.returncode != 0:
            errors.append(f"link {exe.path.name}:\n{r.stdout}{r.stderr}")
        else:
            out.append(exe)
    return out, errors


# ---- running ------------------------------------------------------------------------------------------------------

@dataclass
class Result:
    exe: Exe
    ok: bool
    tests: int
    failures: int
    ignored: int
    output: str
    note: str


def run_exe(exe: Exe, filters: list, timeout: float, strict: bool) -> Result:
    try:
        r = subprocess.run([str(exe.path)] + filters, capture_output=True, text=True, errors="replace",
                           timeout=timeout, cwd=ESP)
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        return Result(exe, False, 0, 0, 0, out, f"timed out after {timeout:g} s")
    out = r.stdout + r.stderr
    m = SUMMARY_RE.search(r.stdout)
    if not m:
        # A failure in a task ends the executable (its thread cannot leave the test): count what ran until then.
        seen = LINE_RE.findall(r.stdout)
        failed = max(1, seen.count("FAIL"))
        return Result(exe, False, len(seen), failed, seen.count("IGNORE"), out,
                      f"ended with exit code {r.returncode} before its summary; later tests did not run")
    tests, failures, ignored = map(int, m.groups())
    ok = r.returncode == 0 and failures == 0 and (ignored == 0 or not strict)
    note = "" if ok else ("ignored tests (--strict)" if failures == 0 and r.returncode == 0 else "")
    return Result(exe, ok, tests, failures, ignored, out, note)


def main():
    ap = argparse.ArgumentParser(description="Build and run the firmware's host tests.")
    ap.add_argument("suites", nargs="*", help="suites to run (default: all)")
    ap.add_argument("-k", dest="filters", action="append", default=[],
                    help="run only tests whose name contains this (repeatable)")
    ap.add_argument("--variant", action="append", default=[], help="run only this variant (repeatable)")
    ap.add_argument("--list", action="store_true", help="list suites, variants and tests, then stop")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 4, help="parallel jobs")
    ap.add_argument("--timeout", type=float, default=60.0, help="seconds an executable may run")
    ap.add_argument("--verbose", "-v", action="store_true", help="show commands and every test's output")
    ap.add_argument("--sanitize", action="store_true", help="AddressSanitizer and UBSan (not with MinGW)")
    ap.add_argument("--coverage", action="store_true", help="build with gcov coverage (data in build_host/)")
    ap.add_argument("--m32", action="store_true", help="build for 4-byte pointers, like the board (needs multilib)")
    ap.add_argument("--strict", action="store_true", help="an ignored test fails the run")
    ap.add_argument("--cc", default=os.environ.get("CC", "gcc"), help="the C compiler (default: $CC or gcc)")
    a = ap.parse_args()

    suites = discover()
    chosen = [suites[n] for n in a.suites if n in suites] if a.suites else list(suites.values())
    missing = [n for n in a.suites if n not in suites]
    if missing:
        fail(f"no suite {', '.join(missing)} (have: {', '.join(suites) or 'none'})")

    if a.list:
        for s in chosen:
            print(f"{s.name}  ({s.dir.relative_to(ESP).as_posix()})")
            for v in s.variants:
                print(f"  variant {v.name}: target {v.target}")
            for rel in s.tests:
                print(f"  {rel}")
                for t in test_names(s.dir / rel):
                    if not a.filters or any(f in t for f in a.filters):
                        print(f"    {t}")
        return 0

    if shutil.which(a.cc) is None:
        fail(f"no C compiler {a.cc}: install gcc (MinGW-w64 with posix threads on Windows), or pass --cc")
    mode = []
    if a.sanitize:
        if os.name == "nt":
            fail("--sanitize needs Linux or macOS: MinGW has no AddressSanitizer")
        mode += ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    if a.coverage:
        mode += ["--coverage"]
    if a.m32:
        mode += ["-m32"]
    b = Build(a.cc, mode, max(1, a.j), a.verbose)

    results, build_errors = [], []
    with concurrent.futures.ThreadPoolExecutor(max_workers=b.jobs) as pool:
        exes = []
        for s in chosen:
            for v in s.variants:
                if a.variant and v.name not in a.variant:
                    continue
                built, errors = build_variant(b, suites, s, v, pool)
                exes += built
                build_errors += [f"[{s.name}/{v.name}] {e}" for e in errors]
        write_compile_db(b)
        for e in build_errors:
            print(f"BUILD FAILED {e}")
        skipped = []
        if a.sanitize or a.coverage:  # what a suite keeps out of an instrumented run is said, not left out silently
            skipped = [e for e in exes if e.test_file.name in suites[e.suite].slow]
            exes = [e for e in exes if e not in skipped]
        if a.filters:  # an executable with no test selected is not run
            exes = [e for e in exes if any(f in t for t in test_names(e.test_file) for f in a.filters)]
        futures = [pool.submit(run_exe, e, a.filters, max(a.timeout, suites[e.suite].timeout), a.strict) for e in exes]
        results = [f.result() for f in futures]

    total = failures = ignored = 0
    for r in results:
        label = f"{r.exe.suite}/{r.exe.variant}/{r.exe.test_file.name}"
        total += r.tests
        failures += r.failures
        ignored += r.ignored
        if r.ok:
            print(f"PASS  {label}  ({r.tests} tests{f', {r.ignored} ignored' if r.ignored else ''})")
            if a.verbose:
                print(r.output)
        else:
            print(f"FAIL  {label}  {r.note}".rstrip())
            print("      " + r.output.strip().replace("\n", "\n      "))
    for e in skipped:
        print(f"SKIP  {e.suite}/{e.variant}/{e.test_file.name}  (slow in its host_test.json: not with --sanitize or --coverage)")
    bad = [r for r in results if not r.ok]
    print(f"\n{total} tests, {failures} failures, {ignored} ignored in {len(results)} executables"
          f"{f', {len(skipped)} skipped' if skipped else ''}"
          f"{f', {len(build_errors)} build errors' if build_errors else ''}")
    if a.coverage:
        print(f"coverage data: {BUILD} (gcov or gcovr)")
    return 1 if bad or build_errors or not results else 0


if __name__ == "__main__":
    sys.exit(main())
