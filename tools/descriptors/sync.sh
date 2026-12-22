#!/usr/bin/env sh
# Runs sync.py (Linux, macOS, Git Bash on Windows) with the repository's Python (tools/find-python.sh).
#   tools/descriptors/sync.sh [--check] [--out DIR] [--boards DIR]
set -e
here="$(cd "$(dirname "$0")" && pwd)"
python="$(sh "$here/../find-python.sh")"
exec "$python" "$here/sync.py" "$@"
