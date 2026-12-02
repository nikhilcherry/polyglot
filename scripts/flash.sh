#!/usr/bin/env bash
# Human-operated only. Build/test automation must never invoke this script.
set -euo pipefail
if [[ ! -t 0 || ! -t 1 ]]; then
    echo 'Use a terminal in person with the board.' >&2
    exit 2
fi
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
pio="$root/.venv-pio/bin/pio"
python="$root/.venv-pio/bin/python"
[[ -x "$pio" && -x "$python" ]] || { echo 'Install the PlatformIO environment first.' >&2; exit 2; }
export PLATFORMIO_CORE_DIR="$root/.pio-core"
printf '%s\n' 'Human hardware procedure. Verify radio approval before booting a transmitting build.' 'Available serial ports:'
ports=$("$python" -c 'from serial.tools.list_ports import comports
for p in sorted(comports()):
    print(p.device, p.location or "", sep="\t")')
[[ -n "$ports" ]] || { echo 'No ports listed.' >&2; exit 1; }
printf '%s\n' "$ports"
read -r -p 'Type the full listed port: ' port
[[ -n "$port" && "$port" != -* ]] && cut -f1 <<<"$ports" | grep -Fx -- "$port" >/dev/null || { echo 'Choose a listed port.' >&2; exit 2; }
read -r -p 'Type the board label (A or B): ' node
[[ "$node" == A || "$node" == B ]] || { echo 'Unknown node.' >&2; exit 2; }
read -r -p 'Type the build (two-node, one-node, b-ir21 or b-ir5): ' build
case "$build/$node" in
    two-node/A|two-node/B) environment=polyglot ;;
    one-node/A) environment=polyglot_one_node ;;
    b-ir21/B) environment=polyglot_b_ir21 ;;
    b-ir5/B) environment=polyglot_b_ir5 ;;
    *) echo 'Unsupported build and node combination.' >&2; exit 2 ;;
esac
if [[ "$node" == B && "$build" != b-ir21 ]]; then
    echo 'This build runs the OLED. Disconnect any transmitter on GPIO21 before flashing.'
fi
expected="FLASH $node $build $port"
printf 'Confirm the physical board label and type exactly "%s"\n' "$expected"
read -r confirmed
[[ "$confirmed" == "$expected" ]] || { echo 'Cancelled.' >&2; exit 1; }
exec flock /tmp/polyglot-pio.lock "$pio" run -d "$root/firmware/node" -e "$environment" -j 2 -t upload --upload-port "$port"
