#!/bin/sh
# States from between two fields: stutter.c saves one in dual core, at each of
# eight frames of the corpus, and of gxgen's "kept", which draws with textures
# that are no longer in RAM, and starts anew in single core with it.
#
#    Tools/stutter/states.sh <core>
#
# A field that the CPU thread has ended and the GPU thread has not may leave
# nothing out of the state: the pictures from there on have to be those of a
# run without one, on both sides, and the core has to stop when it is told to.
# How far the threads are apart is up to the time they get, so it is done
# ROUNDS (4) times; other work for the processor meanwhile helps.
#
#    make FIELD_WEDGE_US=2000
#
# makes a core whose fields often outlast the frontend's wait, which has to
# pass too, with LATE=1: a run may leave its field to the next then, so the
# saving run is elsewhere in the log than the loading one, whose pictures are
# not compared.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. BACKENDS (software vulkan) is what is run; Vulkan needs
# a driver, for which Mesa's lavapipe will do. By hand, for any change to what
# the two threads do at a field's end or to what a state has.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
ROUNDS=${ROUNDS:-4}
BACKENDS=${BACKENDS:-software vulkan}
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
   *) EXE=; LIBS="-ldl -lpthread" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -isystem "$ROOT/Externals/Vulkan-Headers/include" \
   -o "$OUT/states$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen$EXE" "$HERE/gxgen.c"

DIR=$OUT/states-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
for stream in corpus kept; do
   "$OUT/gxgen$EXE" "$DIR/$stream.dff" 1 $stream > /dev/null
done

SINGLE=dolphin_main_cpu_thread=disabled
status=0
fail() {
   echo "states: FAIL ($name: $*; see $DIR/$name.txt and .log)"
   status=1
}

# play <what> [arguments]: its pictures by corpus frame in <name>.sums
play() {
   name=$stream-$1-$backend
   shift
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   timeout 60 "$OUT/states$EXE" "$CORE" "$DIR/$stream.dff" --backend "$backend" --frames 20 \
      --system "$DIR/system" --save "$DIR/save" --check "$@" \
      > "$DIR/$name.txt" 2> "$DIR/$name.log" || fail "the core stopped, or did not when told to"
   tr -d '\r' < "$DIR/$name.txt" |
      sed -n 's/^picture .*corpus=\([0-9]*\) .*hash=\(.*\)/\1 \2/p' |
      LC_ALL=C sort -u > "$DIR/$name.sums"
}
same_pictures() {
   # which frames there is a picture of is up to the time they take
   LC_ALL=C join "$plain" "$DIR/$name.sums" > "$DIR/$name.both"
   [ -s "$DIR/$name.both" ] || fail "no pictures"
   awk '$2 != $3 { n++ } END { exit n > 0 }' "$DIR/$name.both" || fail "other pictures"
}

for stream in corpus kept; do
   for backend in $BACKENDS; do
      play plain --opt $SINGLE
      plain=$DIR/$name.sums
      round=1
      while [ $round -le "$ROUNDS" ]; do
         for frame in 6 7 8 9 10 11 12 13; do
            play "saved-$round-$frame" --state-out "$DIR/state" --state-frame $frame
            same_pictures
            play "loaded-$round-$frame" --state-in "$DIR/state" --state-frame $frame --opt $SINGLE
            [ -n "$LATE" ] || same_pictures
            rm -f "$DIR/state"
         done
         round=$((round + 1))
      done
   done
done

[ $status -eq 0 ] && echo "states: PASS"
exit $status
