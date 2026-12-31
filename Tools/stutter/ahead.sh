#!/bin/sh
# A state after every run, saved into memory the frontend had from the first
# time on and loaded again, as when it runs ahead or rewinds. stutter.c does
# it with the corpus, whose copies of the EFB make the state larger as it
# goes, and with gxgen's "kept", whose textures are no longer in RAM.
#
#    Tools/stutter/ahead.sh <core>
#
# Each has to fit and load, the size the core says has to stay, and the
# pictures have to be those of a run without states. So too with less memory
# than the core asked for, where the state has to do without older copies, and
# where the frontend says when it is done with a state, whose copies stay on
# the GPU then. With runs in between, which are taken back, one and several at
# a time, none may fail, and where it is one, the pictures have to be those of
# a log without the frames that were taken back: none leaves anything behind.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. BACKENDS (software vulkan, and gl where asked for, on a
# context of EGL's with no window) and FRAMES (60) are what is run; Vulkan
# needs a driver, for which Mesa's lavapipe will do. By hand, for
# any change to what a state has or how large it is said to be.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FRAMES=${FRAMES:-60}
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
EGL=
case " $BACKENDS " in *" gl "*) EGL=-DHAVE_EGL; LIBS="$LIBS -lEGL" ;; esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $EGL \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -isystem "$ROOT/Externals/Vulkan-Headers/include" \
   -o "$OUT/ahead$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen$EXE" "$HERE/gxgen.c"

DIR=$OUT/ahead-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
for stream in corpus kept; do
   "$OUT/gxgen$EXE" "$DIR/$stream.dff" 1 $stream > /dev/null
   # the fourth frame is the first that is run ahead of
   "$OUT/gxgen$EXE" --without 4 "$DIR/$stream-without.dff" 1 $stream > /dev/null
done

status=0
fail() {
   echo "ahead: FAIL ($name: $*; see $DIR/$name.txt and .log)"
   status=1
}

# play <what> [arguments]: its pictures by corpus frame in <name>.sums
log=
ram=
play() {
   name=$stream-$1-$backend-$scale
   shift
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   "$OUT/ahead$EXE" "$CORE" "$DIR/$stream$log.dff" $ram --backend "$backend" --frames "$FRAMES" \
      --system "$DIR/system" --save "$DIR/save" --opt dolphin_efb_scale="$scale" --check "$@" \
      > "$DIR/$name.txt" 2> "$DIR/$name.log" || fail "the core stopped"
   tr -d '\r' < "$DIR/$name.txt" |
      sed -n 's/^picture .*corpus=\([0-9]*\) .*hash=\(.*\)/\1 \2/p' |
      LC_ALL=C sort -u > "$DIR/$name.sums"
}
said() { tr -d '\r' < "$DIR/$name.txt" | sed -n "s/^ahead_$1 //p"; }

all_there() {
   [ "$(said failed)" = 0 ] || fail "$(said failed) states not saved or loaded"
   [ "$(said size)" = "$(said largest)" ] ||
      fail "the size went from $(said size) to $(said largest)"
}
same_pictures() {
   # which frames there is a picture of is up to the time they take
   LC_ALL=C join "$plain" "$DIR/$name.sums" > "$DIR/$name.both"
   [ "$(wc -l < "$DIR/$name.both")" -gt $((FRAMES / 2)) ] || fail "too few pictures"
   awk '$2 != $3 { n++ } END { exit n > 0 }' "$DIR/$name.both" || fail "other pictures"
}

# Runs whose pictures are thrown away take none of the others'
all_shown() {
   [ "$(wc -l < "$DIR/$name.sums")" -gt $((FRAMES / 2)) ] || fail "too few pictures"
}

for stream in corpus kept; do
   for backend in $BACKENDS; do
      for scale in 1 2; do
         play plain
         plain=$DIR/$name.sums
         # there is room for 16 copies of the EFB, or 12 at twice the size, and
         # some more: all but two are taken away
         copies=$((18 - scale * 4))
         for short in 0 $((scale * scale * copies * 1351680 + 4194304)); do
            play "short-$short" --ahead 3 --ahead-back 0 --ahead-short "$short"
            all_there
            same_pictures
         done
         play held --ahead 3 --ahead-back 0 --ahead-managed
         all_there
         same_pictures
         # copies of the EFB drawn for RAM alone, after which others are not of all of it
         ram="--opt dolphin_efb_to_texture=disabled --opt dolphin_xfb_to_texture_enable=disabled"
         play ram
         plain=$DIR/$name.sums
         play held-ram --ahead 3 --ahead-back 0 --ahead-managed
         all_there
         same_pictures
         ram=
         log=-without
         play without
         log=
         plain=$DIR/$name.sums
         for back in 1 4; do
            play "back-$back" --ahead 3 --ahead-back $back
            all_there
            all_shown
            [ $back = 4 ] || same_pictures
            play "held-back-$back" --ahead 3 --ahead-back $back --ahead-managed
            all_there
            all_shown
            [ $back = 4 ] || same_pictures
         done
      done
   done
done

[ $status -eq 0 ] && echo "ahead: PASS"
exit $status
