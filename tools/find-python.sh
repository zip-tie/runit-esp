#!/usr/bin/env sh
# Prints the Python of the repository's tools, for the git hooks and tools/descriptors/sync.sh: $PYTHON, the repository's
# .venv (made by runit-project's tools/setup-hooks.*), the active virtualenv, the first python3 / python with jsonschema,
# else the first Python 3.8+ (sync.py then says what is missing). Not the first python3 on PATH: on Windows that is the
# Microsoft Store's, a stub or a Python without the packages.
#   python="$(sh tools/find-python.sh)"
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
venv="${VIRTUAL_ENV:-}"
if [ -n "${PYTHON:-}" ]; then echo "$PYTHON"; exit 0; fi
for py in "$root/.venv/bin/python" "$root/.venv/Scripts/python.exe" \
          "${venv:+$venv/bin/python}" "${venv:+$venv/Scripts/python.exe}"; do
    if [ -n "$py" ] && [ -x "$py" ]; then echo "$py"; exit 0; fi
done
fallback=
for py in python3 python; do
    command -v "$py" >/dev/null 2>&1 || continue
    "$py" -c "import sys; sys.exit(sys.version_info < (3, 8))" >/dev/null 2>&1 || continue
    if "$py" -c "import jsonschema" >/dev/null 2>&1; then echo "$py"; exit 0; fi
    [ -n "$fallback" ] || fallback="$py"
done
if [ -n "$fallback" ]; then echo "$fallback"; exit 0; fi
echo "find-python.sh: Python 3.8+ not found (python3 or python, or a .venv in $root)" >&2
exit 1
