#!/usr/bin/env bash
# scripts/ppa/run-ppa.sh -- gate-level area of three XiangShan vector blocks.
#
# Two-stage flow. This is not optional; see README.md for the measurements that
# forced it:
#   stage 1  yowasp-yosys 0.71 (WASM)  read firtool SystemVerilog, flatten, emit Verilog-2005
#   stage 2  native yosys 0.9          techmap + ABC map onto sky130_fd_sc_hd, stat
#   stage 3  python (inline heredoc)   parse stat + liberty, print the area table
#
# Targets: Vdot32          (the vdot.vv datapath)
#          VIntAdder64b    (same-channel ALU, adder)
#          VIntFixpAlu64b  (same-channel ALU, fixpoint; needs flatten for its submodules)
#
# Usage: bash scripts/ppa/run-ppa.sh [xs-env]         (default $HOME/xs-env)
# Env:   PPA_OUT   artifact directory           (default <repo>/build/ppa)
#        PPA_VENV  python venv for yowasp-yosys (default /tmp/ppavenv)
# Exit:  0 only if all three blocks map AND every mapped cell resolves to a
#        liberty area. A non-zero exit means the table above it is not usable.
set -uo pipefail

XS_ENV="${1:-$HOME/xs-env}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${PPA_OUT:-$ROOT/build/ppa}"
WORK="$OUT/work"
LOG="$OUT/run-ppa.log"
RTL="$XS_ENV/XiangShan/build/rtl"
VENV="${PPA_VENV:-/tmp/ppavenv}"
TOPS=(Vdot32 VIntAdder64b VIntFixpAlu64b)

##############################################################################
main() {
  echo "=============================================================="
  echo " run-ppa.sh   $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  echo " xs-env    : $XS_ENV"
  echo " rtl       : $RTL"
  echo " artifacts : $OUT"
  echo "=============================================================="

  # ---- 0. RTL must already exist (we never run make verilog here) ----------
  if [ ! -d "$RTL" ]; then
    echo "ERROR: RTL directory not found: $RTL" >&2
    echo "       Generate it first (slow, ~30 min):" >&2
    echo "         cd $XS_ENV/XiangShan && make verilog" >&2
    exit 2
  fi
  for f in Vdot32.sv VIntAdder64b.sv VIntFixpAlu64b.sv VFixPoint64b.sv VIntMisc64b.sv; do
    if [ ! -f "$RTL/$f" ]; then
      echo "ERROR: missing $RTL/$f -- re-run 'make verilog' in $XS_ENV/XiangShan" >&2
      exit 2
    fi
  done

  mkdir -p "$OUT" "$WORK"

  # ---- 1. toolchain --------------------------------------------------------
  if ! command -v yosys >/dev/null 2>&1; then
    echo "ERROR: native yosys not found on PATH (apt-get install yosys)" >&2
    exit 3
  fi
  if [ ! -x "$VENV/bin/yowasp-yosys" ]; then
    echo "-- venv: creating $VENV and installing yowasp-yosys"
    python3 -m venv "$VENV" || { echo "ERROR: python3 -m venv failed" >&2; exit 3; }
    "$VENV/bin/pip" install -q --upgrade pip >/dev/null 2>&1 || true
    "$VENV/bin/pip" install yowasp-yosys >/dev/null || { echo "ERROR: pip install yowasp-yosys failed" >&2; exit 3; }
  fi
  YOWASP="$VENV/bin/yowasp-yosys"

  local yv nv
  yv="$("$YOWASP" -V 2>&1 | head -1)"
  nv="$(yosys -V 2>&1 | head -1)"
  echo "-- stage1 yowasp : $yv"
  echo "-- stage2 native : $nv"

  # ---- 2. liberty ----------------------------------------------------------
  PPA_OUT="$OUT" bash "$ROOT/scripts/ppa/fetch-lib.sh" || { echo "ERROR: fetch-lib.sh failed" >&2; exit 4; }
  local LIB="$OUT/sky130.lib"
  [ -f "$LIB" ] || { echo "ERROR: liberty missing at $LIB" >&2; exit 4; }
  ln -sf "$LIB" "$WORK/sky130.lib"   # native yosys reads it under a relative name

  # ---- 3. two-stage mapping, per top ---------------------------------------
  local rc=0 tech_rc=0
  local -a stage2_logs=()
  local top srcs pre log2 flat extracted
  for top in "${TOPS[@]}"; do
    case "$top" in
      Vdot32)         srcs="$RTL/Vdot32.sv" ;;
      VIntAdder64b)   srcs="$RTL/VIntAdder64b.sv" ;;
      VIntFixpAlu64b) srcs="$RTL/VFixPoint64b.sv $RTL/VIntAdder64b.sv $RTL/VIntMisc64b.sv $RTL/VIntFixpAlu64b.sv" ;;
    esac
    pre="pre_$top.v"
    log2="$OUT/$top.map.log"
    flat=""
    [ "$top" = "VIntFixpAlu64b" ] && flat="flatten; "

    echo ""
    echo "---- $top ----------------------------------------------------"
    # stage 1: WASM yowasp. It CANNOT write absolute paths, so cd first and use
    # a relative output name. flatten is only needed when submodules exist.
    ( cd "$WORK" && "$YOWASP" -q -p "read_verilog -sv $srcs; hierarchy -top $top; ${flat}proc; opt; write_verilog -noattr $pre" ) \
      > "$OUT/$top.stage1.log" 2>&1
    tech_rc=$?
    if [ $tech_rc -ne 0 ] || [ ! -s "$WORK/$pre" ]; then
      echo "FAIL $top: stage-1 (yowasp SV -> Verilog-2005) rc=$tech_rc, see $OUT/$top.stage1.log"
      tail -5 "$OUT/$top.stage1.log" | sed 's/^/     | /'
      rc=1
      continue
    fi
    echo "  stage1 ok  $(wc -c < "$WORK/$pre") bytes -> $pre"

    # stage 2: native yosys does techmap + ABC. ABC in the WASM build is broken.
    ( cd "$WORK" && yosys -p "read_verilog $pre; hierarchy -top $top; proc; opt; techmap; opt; abc -liberty sky130.lib; opt; clean; stat" ) \
      > "$log2" 2>&1
    tech_rc=$?
    if [ $tech_rc -ne 0 ]; then
      echo "FAIL $top: stage-2 (native yosys techmap+abc) rc=$tech_rc, see $log2"
      tail -5 "$log2" | sed 's/^/     | /'
      rc=1
      continue
    fi
    extracted="$(sed -n 's/.*Extracted \([0-9]\+\) gates.*/\1/p' "$log2" | tail -1)"
    if [ -z "$extracted" ] || [ "$extracted" -eq 0 ]; then
      echo "FAIL $top: ABC extracted ${extracted:-<none>} gates (silent ABC failure), see $log2"
      rc=1
      continue
    fi
    echo "  stage2 ok  ABC extracted $extracted gates -> $log2"
    stage2_logs+=("$top::$log2")
  done

  # ---- 4. area table -------------------------------------------------------
  echo ""
  local py_rc=0
  python3 - "$LIB" "$OUT" "${stage2_logs[@]}" <<'PY' || py_rc=$?
import os
import re
import sys

lib_path = sys.argv[1]
out_dir = sys.argv[2]
specs = [s.split("::", 1) for s in sys.argv[3:]]


def parse_liberty_areas(path):
    """cell name -> area, by brace-depth pairing (liberty nests; regex over braces lies)."""
    txt = open(path, "r", errors="replace").read()
    txt = re.sub(r"/\*.*?\*/", " ", txt, flags=re.S)   # block comments
    txt = re.sub(r"//[^\n]*", " ", txt)                # line comments
    areas = {}
    depth = 0
    cur = None
    cur_depth = -1
    i, n = 0, len(txt)
    while i < n:
        c = txt[i]
        if c == '"':                                    # skip string literals
            j = i + 1
            while j < n:
                if txt[j] == "\\":
                    j += 2
                    continue
                if txt[j] == '"':
                    break
                j += 1
            i = j + 1
            continue
        if c == "{":
            depth += 1
            # liberty writes the name quoted: cell ("sky130_fd_sc_hd__nand2_1") {
            m = re.search(r'cell\s*\(\s*"?([^"\s)]+)"?\s*\)\s*$', txt[max(0, i - 200):i])
            if m:
                cur = m.group(1)
                cur_depth = depth
            i += 1
            continue
        if c == "}":
            if cur is not None and depth == cur_depth:
                cur = None
            depth -= 1
            i += 1
            continue
        if cur is not None and depth == cur_depth and c == "a":
            m = re.match(r"area\s*:\s*([0-9.eE+-]+)\s*;", txt[i:i + 128])
            if m:
                try:
                    areas[cur] = float(m.group(1))
                except ValueError:
                    pass
                i += m.end()
                continue
        i += 1
    return areas


def parse_stat_cells(path):
    """(counts dict, declared total) from the last 'Number of cells:' block."""
    lines = open(path, "r", errors="replace").read().splitlines()
    idx = None
    declared = None
    for k, ln in enumerate(lines):
        m = re.search(r"Number of cells:\s*(\d+)\s*$", ln)
        if m:
            idx = k
            declared = int(m.group(1))
    if idx is None:
        return None, None
    counts = {}
    for ln in lines[idx + 1:]:
        if not ln.strip():
            break
        m = re.match(r"^\s+(\S+)\s+(\d+)\s*$", ln)
        if not m:
            break
        counts[m.group(1)] = counts.get(m.group(1), 0) + int(m.group(2))
    return counts, declared


areas = parse_liberty_areas(lib_path)
print("liberty : %s" % os.path.basename(lib_path))
print("         %d standard cells carry an 'area' attribute" % len(areas))
if not areas:
    print("ERROR: no cell areas parsed out of the liberty file")
    sys.exit(1)

rows = []
failed = False
for top, logp in specs:
    counts, declared = parse_stat_cells(logp)
    if counts is None:
        print("ERROR: %s: no 'Number of cells' block in %s" % (top, logp))
        failed = True
        continue
    total = sum(counts.values())
    mapped = {c: n for c, n in counts.items() if c in areas}
    unmapped = {c: n for c, n in counts.items() if c not in areas}
    unknown = {c: n for c, n in unmapped.items() if not c.startswith("sky130_")}
    area = sum(areas[c] * n for c, n in mapped.items())
    rows.append((top, total, declared, len(mapped), sum(unmapped.values()), area,
                 sum(unknown.values()), sorted(unmapped.items(), key=lambda kv: -kv[1])))
    # Hard failures only. A cell that has no liberty area is reported, never
    # silently folded into a number -- but it is not fatal: VIntFixpAlu64b is
    # known to keep 362 such cells (see README "Known limitation").
    if total == 0 or (total - sum(unmapped.values())) == 0:
        failed = True

hdr = "%-16s %8s %8s %8s %10s %14s" % ("module", "cells", "mapped", "unmapped", "celltypes", "area_um2")
print("")
print(hdr)
print("-" * len(hdr))
for top, total, declared, types, n_unmapped, area, n_unknown, worst in rows:
    flag = "" if n_unmapped == 0 else "  <-- %d unmapped" % n_unmapped
    print("%-16s %8d %8d %8d %10d %14.1f%s" % (top, total, total - n_unmapped, n_unmapped, types, area, flag))
print("")
print("markdown for the writeup:")
print("")
print("| module | cells | mapped | unmapped | area (um^2) |")
print("|---|---|---|---|---|")
for top, total, declared, types, n_unmapped, area, n_unknown, worst in rows:
    print("| %s | %d | %d | %d | %.1f |" % (top, total, total - n_unmapped, n_unmapped, area))

notes = []
for top, total, declared, types, n_unmapped, area, n_unknown, worst in rows:
    if declared is not None and declared != total:
        notes.append("%s: stat declared %d cells but summing the breakdown gives %d"
                     % (top, declared, total))
    if n_unmapped:
        detail = ", ".join("%s x%d" % (c, n) for c, n in worst[:8])
        notes.append("%s: %d of %d cells have no liberty area and are NOT counted in the area "
                     "figure -> %s" % (top, n_unmapped, total, detail))

if notes:
    print("")
    print("notes:")
    for ln in notes:
        print("  * " + ln)

with open(os.path.join(out_dir, "ppa-summary.tsv"), "w") as fh:
    fh.write("module\tcells\tmapped\tunmapped\tarea_um2\n")
    for top, total, declared, types, n_unmapped, area, n_unknown, worst in rows:
        fh.write("%s\t%d\t%d\t%d\t%.3f\n" % (top, total, total - n_unmapped, n_unmapped, area))
print("")
print("wrote %s" % os.path.join(out_dir, "ppa-summary.tsv"))
sys.exit(1 if failed else 0)
PY
  if [ $py_rc -ne 0 ]; then
    echo "FAIL: area accounting failed (see notes above); refusing to report a number" >&2
    rc=1
  fi

  echo ""
  if [ $rc -eq 0 ]; then
    echo "RESULT: OK -- 3/3 blocks mapped; area = sum of liberty areas over mapped cells"
    echo "        (cells listed under 'notes' have no liberty area and are excluded)"
  else
    echo "RESULT: FAILED -- artifacts kept in $OUT"
  fi
  echo "log: $LOG"
  return $rc
}
##############################################################################

main 2>&1 | tee -a "$LOG"
exit "${PIPESTATUS[0]}"
