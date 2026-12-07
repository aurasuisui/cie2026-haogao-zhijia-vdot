#!/usr/bin/env bash
# Reproduce the unified performance measurement (N=100, ser + thru).
# Usage: bash scripts/reproduce-perf.sh <path-to-xs-env> [log-path]
set -euo pipefail

XS_ENV="${1:-$HOME/xs-env}"
AM_HOME="${AM_HOME:-$XS_ENV/nexus-am}"
EMU="$XS_ENV/XiangShan/build/emu"
LOG="${2:-$HOME/logs/perf-n100-v2.log}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
USE_VWADD_WV="${USE_VWADD_WV:-0}"

export AM_HOME
mkdir -p "$(dirname "$LOG")"

if [ -d "$ROOT/sw/cie-vdot-perf" ]; then
  mkdir -p "$AM_HOME/apps/cie-vdot-perf"
  cp -f "$ROOT/sw/cie-vdot-perf/cie-vdot-perf.c" "$AM_HOME/apps/cie-vdot-perf/cie-vdot-perf.c"
  cp -f "$ROOT/sw/cie-vdot-perf/Makefile" "$AM_HOME/apps/cie-vdot-perf/Makefile"
fi

echo "== building cie-vdot-perf (USE_VWADD_WV=$USE_VWADD_WV) =="
make -C "$AM_HOME/apps/cie-vdot-perf" clean ARCH=riscv64-xs >/dev/null
make -C "$AM_HOME/apps/cie-vdot-perf" ARCH=riscv64-xs USE_VWADD_WV="$USE_VWADD_WV"

echo "measuring (N=100 ser + thru, ~15-20 min at ~190 cycles/s), log: $LOG"
"$EMU" -i "$AM_HOME/apps/cie-vdot-perf/build/cie-vdot-perf-riscv64-xs.bin" --no-diff -C 400000 > "$LOG" 2>&1

echo "== check lines =="
grep -aE '^\[(gat|ngt|opt|acc|vdot)\]' "$LOG"
echo "== result lines =="
grep -aE '^\[(B|BO|BA|BV)\]' "$LOG"
echo "== trap & summary =="
grep -aE 'HIT GOOD TRAP|cycleCnt|Host time' "$LOG" || true

if ! grep -aq "HIT GOOD TRAP" "$LOG"; then
  echo "ERROR: HIT GOOD TRAP not found in $LOG" >&2
  exit 1
fi

echo "== 换算 (ser=(ser-nop_ser)/N, thru=thru/(4*N)) =="
awk '
{ gsub(/\r/, "") }
/^\[B\] N=/ {
  n=$2; sub("N=","",n); n+=0
  nop=$3; sub("nop=","",nop); nop+=0
  split($4, g, ","); sub("gat=","",g[1]); gL=g[1]+0; gT=g[2]+0
  split($5, ng, ","); sub("ngt=","",ng[1]); nL=ng[1]+0; nT=ng[2]+0
}
/^\[BO\] N=/ {
  split($3, o, ","); sub("opt=","",o[1]); oL=o[1]+0; oT=o[2]+0
}
/^\[BV\] N=/ {
  split($3, v, ","); sub("vdot=","",v[1]); vL=v[1]+0; vT=v[2]+0
}
END {
  if (n <= 0) { print "ERROR: missing [B] line" > "/dev/stderr"; exit 1 }
  gat_ser  = (gL - nop) / n;  gat_thru  = gT / (4 * n)
  ngt_ser  = (nL - nop) / n;  ngt_thru  = nT / (4 * n)
  opt_ser  = (oL - nop) / n;  opt_thru  = oT / (4 * n)
  vdot_ser = (vL - nop) / n;  vdot_thru = vT / (4 * n)
  printf "N=%d nop_ser=%d\n", n, nop
  printf "gat:  ser=%.2f cyc, thru=%.2f cyc/4elem\n", gat_ser, gat_thru
  printf "ngt:  ser=%.2f cyc, thru=%.2f cyc/4elem\n", ngt_ser, ngt_thru
  printf "opt:  ser=%.2f cyc, thru=%.2f cyc/4elem\n", opt_ser, opt_thru
  printf "vdot: ser=%.2f cyc, thru=%.2f cyc/4elem\n", vdot_ser, vdot_thru
  if (vdot_ser > 0 && vdot_thru > 0) {
    best_ser = gat_ser
    if (ngt_ser < best_ser) best_ser = ngt_ser
    if (opt_ser > 0 && opt_ser < best_ser) best_ser = opt_ser
    best_thru = gat_thru
    if (ngt_thru < best_thru) best_thru = ngt_thru
    if (opt_thru > 0 && opt_thru < best_thru) best_thru = opt_thru
    printf "speedup(vdot vs gat):  ser=%.2fx, thru=%.2fx\n", gat_ser / vdot_ser, gat_thru / vdot_thru
    printf "speedup(vdot vs ngt):  ser=%.2fx, thru=%.2fx\n", ngt_ser / vdot_ser, ngt_thru / vdot_thru
    if (oL > 0) {
      printf "speedup(vdot vs opt):  ser=%.2fx, thru=%.2fx\n", opt_ser / vdot_ser, opt_thru / vdot_thru
    }
    printf "speedup(vdot vs best): ser=%.2fx, thru=%.2fx\n", best_ser / vdot_ser, best_thru / vdot_thru
  }
}' "$LOG"
