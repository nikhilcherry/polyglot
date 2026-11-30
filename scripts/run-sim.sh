#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
python="$root/.venv-finale/bin/python"
[[ -x "$python" ]] || { echo 'Set up .venv-finale using README.md.' >&2; exit 1; }
cd "$root"
echo 'SIMULATED — Polyglot local demo on http://127.0.0.1:8770'
exec "$python" -m polyglot.daemon --host 127.0.0.1 --port 8770 --data "$root/data/simulated"
