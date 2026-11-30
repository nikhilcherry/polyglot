#!/usr/bin/env bash
# One stage sentence per fresh session. --check observes local stdio, CLI and outbound tool metadata.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
python="$root/.venv-finale/bin/python"
[[ -x "$python" ]] || { echo "Set up .venv-finale using README.md." >&2; exit 1; }
exec "$python" -I -c 'import sys; sys.path.insert(0, sys.argv.pop(1)); from polyglot.claude_demo import launch; launch()' "$root" "$@"
