#!/usr/bin/env bash
# Apply the vdot.vv patches (and Vdot32.scala) to a XiangShan / YunSuan / NEMU checkout.
# Usage: bash scripts/apply-patches.sh <path-to-xs-env> [--no-nemu] [--check]
#   e.g. bash scripts/apply-patches.sh ~/xs-env
set -euo pipefail

XS_ENV="$HOME/xs-env"
if [ $# -gt 0 ] && [[ "$1" != --* ]]; then
  XS_ENV="$1"
  shift
fi

NO_NEMU=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
  case "$1" in
    --no-nemu) NO_NEMU=1 ;;
    --check)   CHECK_ONLY=1 ;;
    -h|--help)
      echo "Usage: bash scripts/apply-patches.sh <path-to-xs-env> [--no-nemu] [--check]"
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      echo "Usage: bash scripts/apply-patches.sh <path-to-xs-env> [--no-nemu] [--check]" >&2
      exit 2
      ;;
  esac
  shift
done

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XS="$XS_ENV/XiangShan"
YS="$XS_ENV/XiangShan/yunsuan"
NEMU="$XS_ENV/NEMU"

XS_PATCH="$ROOT/rtl/xiangshan-vdot.patch"
VDOT_SCALA="$ROOT/rtl/new/src/main/scala/xiangshan/backend/fu/vector/Vdot32.scala"
YS_PATCH="$ROOT/rtl/yunsuan-vdot.patch"
NEMU_PATCH="$ROOT/nemu/nemu-vdot.patch"
VDOT_DST="$XS/src/main/scala/xiangshan/backend/fu/vector/Vdot32.scala"

for f in "$XS_PATCH" "$VDOT_SCALA" "$YS_PATCH" "$NEMU_PATCH"; do
  [ -f "$f" ] || { echo "missing required file: $f" >&2; exit 1; }
done

[ -e "$XS/.git" ] || { echo "not a XiangShan checkout: $XS" >&2; exit 1; }
[ -e "$YS/.git" ] || { echo "not a yunsuan checkout: $YS" >&2; exit 1; }

echo "== Pre-flight check =="
git -C "$XS" apply --check "$XS_PATCH"
echo "   XiangShan patch check OK"
git -C "$YS" apply --check "$YS_PATCH"
echo "   YunSuan patch check OK"

APPLY_NEMU=0
if [ "$NO_NEMU" -eq 0 ] && [ -e "$NEMU/.git" ]; then
  git -C "$NEMU" apply --check "$NEMU_PATCH"
  echo "   NEMU patch check OK"
  APPLY_NEMU=1
elif [ "$NO_NEMU" -eq 1 ]; then
  echo "   NEMU skipped (--no-nemu)"
else
  echo "   NEMU skipped ($NEMU/.git not found)"
fi

if [ "$CHECK_ONLY" -eq 1 ]; then
  echo
  echo "Check passed (--check). No files modified."
  exit 0
fi

echo "== XiangShan =="
git -C "$XS" apply --stat "$XS_PATCH"
git -C "$XS" apply        "$XS_PATCH"
mkdir -p "$(dirname "$VDOT_DST")"
cp "$VDOT_SCALA" "$VDOT_DST"
echo "   applied (DecodeUnit.scala, VecDecoder.scala, VIAluFix.scala) + copied Vdot32.scala"

echo "== YunSuan =="
git -C "$YS" apply --stat "$YS_PATCH"
git -C "$YS" apply        "$YS_PATCH"
echo "   applied (VialuOpcode.scala, package.scala)"

if [ "$APPLY_NEMU" -eq 1 ]; then
  echo "== NEMU =="
  git -C "$NEMU" apply --stat "$NEMU_PATCH"
  git -C "$NEMU" apply        "$NEMU_PATCH"
  echo "   applied (nemu-vdot.patch)"
fi

echo
echo "Done. Next:"
echo "  cd $XS && make emu -j\$(nproc)   # ~30 min on 16 cores"
if [ "$APPLY_NEMU" -eq 1 ]; then
  echo "  cd $NEMU && make -j\$(nproc)    # rebuild NEMU interpreter & difftest .so"
fi
