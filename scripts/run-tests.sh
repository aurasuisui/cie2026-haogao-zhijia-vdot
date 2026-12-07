#!/usr/bin/env bash
# Run the vdot.vv functional/illegal/fuzz tests (AM apps) on the emulator.
# Usage: bash scripts/run-tests.sh <path-to-xs-env> [--diff <nemu-so>] [--apps "a b"]
set -euo pipefail

usage() {
  echo "Usage: bash scripts/run-tests.sh <path-to-xs-env> [--diff <nemu-so>] [--apps \"a b\"]"
}

XS_ENV="$HOME/xs-env"
if [ $# -gt 0 ] && [[ "$1" != --* ]]; then
  XS_ENV="$1"
  shift
fi

USE_DIFF=0
DIFF_SO=""
APPS_EXPLICIT=0
APPS_ARG=""

while [ $# -gt 0 ]; do
  case "$1" in
    --diff)
      USE_DIFF=1
      if [ $# -ge 2 ] && [[ "$2" != --* ]]; then
        DIFF_SO="$2"
        shift
      else
        DIFF_SO="$XS_ENV/NEMU/build/riscv64-nemu-interpreter-so"
      fi
      ;;
    --diff=*)
      USE_DIFF=1
      DIFF_SO="${1#--diff=}"
      ;;
    --apps)
      [ $# -ge 2 ] || { echo "--apps requires an argument" >&2; usage >&2; exit 2; }
      APPS_EXPLICIT=1
      APPS_ARG="$2"
      shift
      ;;
    --apps=*)
      APPS_EXPLICIT=1
      APPS_ARG="${1#--apps=}"
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
  shift
done

EMU="$XS_ENV/XiangShan/build/emu"
export AM_HOME="${AM_HOME:-$XS_ENV/nexus-am}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MAX_CYCLES="${MAX_CYCLES:-1500000}"
LOG_DIR="${LOG_DIR:-/tmp/vdot-test-logs}"

DIFF_ARGS=(--no-diff)
if [ "$USE_DIFF" -eq 1 ]; then
  [ -f "$DIFF_SO" ] || { echo "nemu difftest .so not found: $DIFF_SO" >&2; exit 1; }
  DIFF_ARGS=(--diff "$DIFF_SO")
  echo "difftest against $DIFF_SO"
fi

[ -x "$EMU" ] || { echo "emulator not found or not executable: $EMU" >&2; exit 1; }

# Default regression suite (11 existing tests + cie-vdot-n9-arch added in M4;
# cie-vdot-n9-arch is skipped only when running the default list before M4 creates it).
DEFAULT_APPS="cie-vdot cie-vdot-ill cie-vdot-n1-pos cie-vdot-n2-neg cie-vdot-n3-vl cie-vdot-n4-mask cie-vdot-n5-vstart cie-vdot-n6-illegal cie-vdot-n7-illegal-matrix cie-vdot-n7-probe cie-vdot-n8-fuzz cie-vdot-n9-arch"

if [ "$APPS_EXPLICIT" -eq 1 ]; then
  TARGET_APPS="$APPS_ARG"
  EXPLICIT_MODE=1
elif [ -n "${APPS+x}" ]; then
  TARGET_APPS="$APPS"
  EXPLICIT_MODE=1
else
  TARGET_APPS="$DEFAULT_APPS"
  EXPLICIT_MODE=0
fi

mkdir -p "$LOG_DIR"

passed=0
failed=0
skipped=0

for app in $TARGET_APPS; do
  src="$AM_HOME/apps/$app"
  if [ ! -d "$src" ]; then
    if [ -d "$ROOT/sw/$app" ]; then
      echo "  sync $ROOT/sw/$app -> $src"
      mkdir -p "$AM_HOME/apps"
      cp -r "$ROOT/sw/$app" "$src"
    elif [ "$EXPLICIT_MODE" -eq 0 ] && [ "$app" = "cie-vdot-n9-arch" ]; then
      echo "skip $app (pending M4; not found in $AM_HOME/apps or $ROOT/sw)"
      skipped=$((skipped + 1))
      continue
    else
      echo "FAIL $app (missing in both $AM_HOME/apps and $ROOT/sw)" >&2
      failed=$((failed + 1))
      continue
    fi
  fi

  echo "== $app =="
  if ! make -C "$src" ARCH=riscv64-xs >/dev/null; then
    echo "FAIL $app (make ARCH=riscv64-xs failed)" >&2
    failed=$((failed + 1))
    continue
  fi

  bin="$src/build/$app-riscv64-xs.bin"
  if [ ! -f "$bin" ]; then
    echo "FAIL $app (binary missing: $bin)" >&2
    failed=$((failed + 1))
    continue
  fi

  log_file="$LOG_DIR/$app.log"
  set +e
  "$EMU" -i "$bin" "${DIFF_ARGS[@]}" -C "$MAX_CYCLES" >"$log_file" 2>&1
  emu_rc=$?
  set -e

  awk '!/^\[PERF \]/ && /checks|GOOD TRAP|BAD TRAP|ABORT|Mismatch|different at pc|mcause|PASS|FAIL/' "$log_file"

  reasons=""
  if [ "$emu_rc" -ne 0 ]; then
    reasons="emu_rc=$emu_rc"
  fi
  if ! grep -aq "HIT GOOD TRAP" "$log_file"; then
    reasons="${reasons:+$reasons, }missing HIT GOOD TRAP"
  fi
  if grep -av '^\[PERF \]' "$log_file" | grep -aqE 'ABORT|different at pc|\bMismatch\b|BAD TRAP|-> FAIL|\[ILLEGAL-TEST\] FAIL|^FAIL '; then
    reasons="${reasons:+$reasons, }matched failure keyword"
  fi

  if [ -z "$reasons" ]; then
    echo "PASS $app (rc=0, log=$log_file)"
    passed=$((passed + 1))
  else
    echo "FAIL $app ($reasons, log=$log_file)" >&2
    failed=$((failed + 1))
  fi
done

echo
echo "=== Summary: passed=$passed failed=$failed skipped=$skipped (log_dir=$LOG_DIR) ==="
if [ "$failed" -ne 0 ] || [ "$passed" -eq 0 ]; then
  exit 1
fi
