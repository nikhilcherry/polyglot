#!/usr/bin/env bash
set -euo pipefail
src="$(cd "$(dirname "$0")/../../firmware/node/src" && pwd)"
here="$(cd "$(dirname "$0")" && pwd)"
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -Werror -I"$src" \
  "$here/${2:-bridge}.cpp" "$src"/polyglot/{store,rules,serial_api,ac_ir,matcher,matcher_gate,frame,capture,capture_decode}.cpp \
  -lcrypto -o "${1:?output binary path}"
