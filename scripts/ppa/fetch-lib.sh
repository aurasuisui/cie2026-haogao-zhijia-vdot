#!/usr/bin/env bash
# scripts/ppa/fetch-lib.sh -- download and cache the sky130 liberty used for area.
#
# Process corner: sky130_fd_sc_hd tt_025C_1v80 (OpenROAD-flow-scripts copy).
# Cache rule: if build/ppa/sky130.lib already exists and is > 10 MB, do nothing
# (the file is 12.8 MB; a truncated/garbage file is caught by the size check).
#
# Usage: bash scripts/ppa/fetch-lib.sh
# Env:   PPA_OUT        override the artifact directory (default <repo>/build/ppa)
#        SKY130_LIB_URL override the download URL
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT_DIR="${PPA_OUT:-$ROOT/build/ppa}"
LIB="$OUT_DIR/sky130.lib"
LIB_URL="${SKY130_LIB_URL:-https://raw.githubusercontent.com/The-OpenROAD-Project/OpenROAD-flow-scripts/master/flow/platforms/sky130hd/lib/sky130_fd_sc_hd__tt_025C_1v80.lib}"
MIN_BYTES=$((10 * 1024 * 1024))

mkdir -p "$OUT_DIR"

if [ -f "$LIB" ]; then
  size="$(stat -c %s "$LIB" 2>/dev/null || echo 0)"
  if [ "$size" -gt "$MIN_BYTES" ]; then
    echo "skip: cached $LIB ($size bytes > $MIN_BYTES) -- no download"
    exit 0
  fi
  echo "stale: $LIB ($size bytes <= $MIN_BYTES) -- re-downloading"
fi

echo "fetch: sky130_fd_sc_hd tt_025C_1v80 liberty"
echo "  url : $LIB_URL"
echo "  dest: $LIB"

tmp="$LIB.part"
rm -f "$tmp"
if ! curl -fsSL --retry 3 --connect-timeout 20 -o "$tmp" "$LIB_URL"; then
  echo "ERROR: download failed: $LIB_URL" >&2
  echo "       (no network? put the file at $LIB manually, or set SKY130_LIB_URL)" >&2
  rm -f "$tmp"
  exit 1
fi

size="$(stat -c %s "$tmp")"
if [ "$size" -le "$MIN_BYTES" ]; then
  echo "ERROR: downloaded file is only $size bytes (<= $MIN_BYTES), refusing it" >&2
  rm -f "$tmp"
  exit 1
fi

mv "$tmp" "$LIB"
echo "saved: $LIB ($size bytes)"
