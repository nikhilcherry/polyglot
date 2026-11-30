#!/usr/bin/env bash
# Start the simulator by default. Extra arguments go to the finale daemon.
# A human can provide --serial PORT for a qualified Heltec Node A.
set -euo pipefail
cd "$(dirname "$0")"
if [ ! -x .venv-finale/bin/python ]; then
  python3 -m venv .venv-finale
  .venv-finale/bin/pip install -q -e ".[dev]"
fi
if (( $# == 0 )); then
  echo 'SIMULATED — Open http://127.0.0.1:8770'
fi
exec .venv-finale/bin/python -m polyglot.daemon "$@"
