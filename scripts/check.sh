#!/usr/bin/env bash
# Local checks only. Never call the human flashing or serial procedures.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
export PYTHONDONTWRITEBYTECODE=1
export PYTHONPATH="$root"
export PLATFORMIO_CORE_DIR="$root/.pio-core"
export PLATFORMIO_RUN_JOBS=2
export PLATFORMIO_SETTING_ENABLE_TELEMETRY=no
python="$root/.venv-finale/bin/python"
pio="$root/.venv-pio/bin/pio"
out=$(mktemp -d -t polyglot-check-XXXXXXXX)
checks=('environment' 'original experiment' 'Python and host integration' 'DriveLink native suites' 'finale synthetic benchmarks' 'two-node firmware' 'one-node firmware' 'radio settings and repository hygiene')
index=0
trap 'rc=$?; if (( rc )); then printf "FAILED: %s (exit %d)\n" "${checks[index]}" "$rc" >&2; for (( j=index+1; j<${#checks[@]}; j++ )); do printf "NOT RUN: %s\n" "${checks[j]}" >&2; done; fi; printf "Check artifacts: %s\n" "$out"' EXIT
step() { index=$1; printf '\nChecking %s\n' "${checks[index]}"; }
step 0
for tool in git flock g++ sha256sum; do command -v "$tool" >/dev/null || { echo "Missing tool: $tool"; exit 1; }; done
for tool in "$python" "$pio"; do [[ -x "$tool" ]] || { echo "Missing executable: $tool"; exit 1; }; done
# This gate builds the public configuration. A human's private board header
# belongs only in their installation build, never in a verification artifact.
if [[ -n $(find firmware/node/include firmware/node/src -iname secrets.h -print -quit) ]]; then
  echo 'Local board settings are present. Run the public build check in a fresh local checkout.' >&2
  exit 1
fi
"$python" -c 'import pathlib,polyglot; p=pathlib.Path(polyglot.__file__).resolve(); print(p); assert p.parent.parent == pathlib.Path.cwd()'
git rev-parse HEAD
step 1
baseline="$root/tests/baseline/predict-experiment"
"$python" -I -B "$baseline/robust.py" "$baseline/solve.py" "$baseline/raw.txt" | tee "$out/original-experiment.txt"
"$python" - "$out/original-experiment.txt" <<'PY'
from pathlib import Path
import re, sys
report = Path(sys.argv[1]).read_text()
checks = {
    "3 taught 18,21,28 inside": (56, 38, 304, 0, 144),
    "5 taught inside, jitter 12%": (56, 8, 85, 11, 240),
}
for label, expected in checks.items():
    row = next((line for line in report.splitlines() if line.startswith(label)), "")
    values = tuple(map(int, re.findall(r"(?:usable|all-right|right|wrong|abstain)=(\d+)", row)))
    if values != expected:
        raise SystemExit(f"Original experiment differs for {label}: {values}, expected {expected}")
PY
step 2
"$python" -m pytest -q tests firmware/node/tools/outdoor_test/tests
step 3
flock /tmp/polyglot-pio.lock "$pio" test -d firmware/node -e native | tee "$out/native-tests.txt"
step 4
"$python" -m polyglot.predict.evaluate synthetic --output "$out/synthetic-report.json"
step 5
flock /tmp/polyglot-pio.lock "$pio" run -d firmware/node -e polyglot -j 2 | tee "$out/two-node-build.txt"
step 6
flock /tmp/polyglot-pio.lock "$pio" run -d firmware/node -e polyglot_one_node -j 2 | tee "$out/one-node-build.txt"
step 7
echo '8d50d8ed31549ad01f5995dde922d1aa0df1bc630ca0cb142c0c80b81be6d161  firmware/node/include/config/radio_config.h' | sha256sum -c -
"$python" "$root/scripts/check-repo.py"
printf '\nLocal checks passed. Human hardware results are recorded separately in docs/BENCH.md.\n'
