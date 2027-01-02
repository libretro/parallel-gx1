#!/bin/sh
# Two of the core in a netplay session, as RetroArch has them for a state this
# large: who joins loads the host's state, and both run the same fields from
# there. netplay.c writes a program that gives the GPU work and counts until it
# is done, and runs it on the core.
#
#    Tools/stutter/netplay.sh <core>
#
# The console's RAM has to be the same on both after each field, on one core and
# on two.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. FIELDS (120) is how many are compared. By hand, for any
# change to the FIFO, to the timing or to what a state has.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FIELDS=${FIELDS:-120}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/netplay$EXE" "$HERE/netplay.c" $LIBS

DIR=$OUT/netplay-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/netplay$EXE" "$DIR/netplay.dol"

status=0

# play <host|client> <name> [option=value]...: a hash for each field in <name>-<who>.txt
play() {
   who=$1
   name=$2
   shift 2
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   if ! (cd "$DIR" && "$OUT/netplay$EXE" "$CORE" netplay.dol "$DIR/system" "$DIR/save" \
         "$who" netplay.state "$FIELDS" "$@") > "$DIR/$name-$who.txt" 2> "$DIR/$name-$who.log"
   then
      echo "netplay: FAIL ($name, the $who; see $DIR/$name-$who.txt and .log)"
      status=1
   fi
}

session() {
   play host "$@"
   play client "$@"
   if ! cmp -s "$DIR/$1-host.txt" "$DIR/$1-client.txt"; then
      echo "netplay: FAIL ($1): not the same on both; see $DIR/$1-host.txt and -client.txt"
      status=1
   fi
   # the program does go on
   if [ "$(awk '{ print $2 }' "$DIR/$1-host.txt" | sort -u | wc -l)" -le $((FIELDS / 2)) ]; then
      echo "netplay: FAIL ($1): nothing happened"
      status=1
   fi
}

session one-core dolphin_main_cpu_thread=disabled
session two-cores dolphin_main_cpu_thread=enabled
session two-cores-ram dolphin_main_cpu_thread=enabled dolphin_efb_to_texture=disabled
session two-cores-sync dolphin_main_cpu_thread=enabled dolphin_sync_gpu=enabled

[ $status -eq 0 ] && echo "netplay: PASS"
exit $status
