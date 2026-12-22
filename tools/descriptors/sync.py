"""Regenerates enums.json, limits.json and errors.json, collects the bundle, then checks everything against the schemas
and the references between descriptors and to the C op tables (crosscheck.py).

  python tools/descriptors/sync.py                 regenerate (errors.json in git, the bundle in dist/descriptors)
  python tools/descriptors/sync.py --check         CI: change nothing in git, fail when errors.json is out of date
  python tools/descriptors/sync.py --out DIR       the bundle elsewhere (or RUNIT_BUNDLE_OUT)
  python tools/descriptors/sync.py --boards DIR    also validate and bundle the board descriptors of DIR

Needs Python 3.8+ with jsonschema (requirements.txt). sync.sh / sync.ps1 pick the repository's .venv when it has one.
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
STEPS = ("generate_enums.py", "generate_limits.py", "generate_firmware.py", "generate_errors.py", "generate_bundle.py",
         "validate_schemas.py", "crosscheck.py")

if any(arg in ("-h", "--help") for arg in sys.argv[1:]):
    print(__doc__)
    sys.exit(0)
unknown = [a for i, a in enumerate(sys.argv[1:]) if a.startswith("-") and a not in ("--check", "--out", "--boards")
           and not a.startswith(("--out=", "--boards="))]
if unknown:
    sys.exit(f"ERROR: unknown option {unknown[0]} (see --help)")

for script in STEPS:
    if subprocess.run([sys.executable, str(HERE / script), *sys.argv[1:]], cwd=str(HERE.parents[1])).returncode:
        sys.exit(1)
