#!/bin/sh
# The memory of a GameCube game's own virtual addresses, which is there from
# the first write on: vmem.c has a program use it, with states in between.
#
#    Tools/stutter/vmem.sh <core> [other core]
#
# With another core, one from before a change to states say, each loads the
# other's state as well. CPUS (this machine's JIT and 0, the interpreter) is
# the CPU's cores it is run on, as Dolphin.ini has them, each with fastmem
# and without.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to Core/HW/Memmap.c or the BATs
# of Core/PowerPC/MMU.c.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
OTHER=${2:-$1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
case "$(uname -m)" in
   arm64|aarch64) JIT=4 ;;
   *) JIT=1 ;;
esac
CPUS=${CPUS:-$JIT 0}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [other core]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
case "$OTHER" in /*) ;; *) OTHER=$PWD/$OTHER ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/vmem$EXE" "$HERE/vmem.c" $LIBS

DIR=$OUT/vmem-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/vmem$EXE" "$DIR/vmem.dol"

status=0
# play <name> <core> save|load <state>
play() {
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   printf '[Core]\nCPUCore = %s\nFastmem = %s\nFastmemArena = %s\n' "$cpu" "$fastmem" \
      "$fastmem" > "$DIR/save/User/Config/Dolphin.ini"
   if ! "$OUT/vmem$EXE" "$2" "$DIR/vmem.dol" "$DIR/system" "$DIR/save" "$3" "$DIR/$4" \
         > "$DIR/$1.txt" 2> "$DIR/$1.log"; then
      echo "vmem: FAIL ($1; see $DIR/$1.txt and .log)"
      status=1
   fi
}
for cpu in $CPUS; do
   for fastmem in True False; do
      name=cpu-$cpu-$fastmem
      play "$name-save" "$CORE" save state
      play "$name-load" "$CORE" load state
      [ "$CORE" = "$OTHER" ] && continue
      play "$name-load-by-other" "$OTHER" load state
      play "$name-save-of-other" "$OTHER" save other
      play "$name-load-of-other" "$CORE" load other
   done
done
rm -f "$DIR/state" "$DIR/other"

[ $status -eq 0 ] && echo "vmem: PASS"
exit $status
