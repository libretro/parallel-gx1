#!/bin/sh
# The specialized shaders and the ubershaders, which stand in for them until
# they are built, draw the same: gxgen.c makes frames with draws whose state
# is set by chance, and stutter.c plays them on Vulkan with each kind alone.
#
#    Tools/stutter/shaders.sh <core>
#
# Every shader has to build, and the pictures have to be the same: at the
# console's resolution, at twice that, with the depth worked out in the
# shader, with the lighting done for each pixel and with colors of as many
# bits as the console's. With BACKEND=gl it is on OpenGL, where Mesa's
# llvmpipe has the ubershaders blend by themselves, as they do on a tile-based
# GPU: not in whole steps as the driver does it, so values up to NEAR (12)
# apart are the same there, and colors of fewer bits, of which a step makes
# more, are left out. There, and with the lighting done for each pixel, FAR
# (100) pixels of a frame may differ, where the compiler's rounding of the two
# puts a color on either side of a step; elsewhere none may.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for each
# that does not. SEEDS (1) are the runs of chance, a few of them for more. Each
# time it runs it makes a directory of its own in OUT, and leaves it there. Vulkan needs a
# driver, for which Mesa's lavapipe will do. By hand, for any change to the
# shaders' generators or to the constants they read.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
SEEDS=${SEEDS:-1}
BACKEND=${BACKEND:-vulkan}
if [ "$BACKEND" = gl ]; then
   NEAR=${NEAR:-12}
   EXACT=${FAR:-100}
else
   NEAR=${NEAR:-0}
   EXACT=0
fi
FAR=${FAR:-100}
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
if [ "$BACKEND" = gl ]; then
   EGL=-DHAVE_EGL
   LIBS="$LIBS -lEGL"
fi
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $EGL \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -isystem "$ROOT/Externals/Vulkan-Headers/include" \
   -o "$OUT/shaders$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen$EXE" "$HERE/gxgen.c"

DIR=$(mktemp -d "$OUT/shaders.XXXXXX")
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"

status=0
fail() {
   echo "shaders: FAIL ($name: $*; see $DIR/$name-*)"
   status=1
}

# play <mode> [arguments]: the shaders of a compilation mode, 0 or 1; each
# picture's number and hash in <name>-<mode>.sums
play() {
   run=$DIR/$name-$1
   mode=$1
   shift
   mkdir -p "$run"
   timeout 600 "$OUT/shaders$EXE" "$CORE" "$DIR/$name.dff" --backend "$BACKEND" --frames 20 \
      --system "$DIR/system" --save "$run" --check "$@" \
      --opt dolphin_main_cpu_thread=disabled --opt dolphin_shader_compilation_mode="$mode" \
      > "$run.txt" 2> "$run.log" || fail "the core stopped"
   if grep -q "could not build a shader" "$run.log"; then
      fail "a shader did not build"
   fi
   tr -d '\r' < "$run.txt" |
      sed -n 's/^picture .*corpus=\([0-9]*\) .*hash=\(.*\)/\1 \2/p' > "$run.sums"
   [ "$(wc -l < "$run.sums")" -ge 14 ] || fail "too few pictures"
   return $status
}

# begin <what>: a stream of its own
begin() {
   name=$seed-$1
   stream=$((stream + 1))
   "$OUT/gxgen$EXE" "$DIR/$name.dff" 1 random "${chance:-$seed$stream}" > /dev/null
}

# same <what> [arguments]: no more than <most> pixels of a frame may differ
same() {
   begin "$1"
   shift
   play 0 "$@" &
   play 1 "$@" || status=1
   wait $! || status=1
   if cmp -s "$DIR/$name-0.sums" "$DIR/$name-1.sums"; then
      return
   fi

   # how much: once more, with the pictures
   name=$name-pictures
   cp "$DIR/${name%-pictures}.dff" "$DIR/$name.dff"
   mkdir "$DIR/$name-0-of" "$DIR/$name-1-of"
   play 0 "$@" --pictures "$DIR/$name-0-of" &
   play 1 "$@" --pictures "$DIR/$name-1-of" || status=1
   wait $! || status=1
   for picture in "$DIR/$name-0-of"/*; do
      other=$DIR/$name-1-of/${picture##*/}
      if [ ! -f "$other" ]; then
         fail "no ${picture##*/} of the ubershaders"
      else
         # three bytes of a pixel's four
         bytes=$(cmp -l "$picture" "$other" | awk -v near="$NEAR" '
            function value(octal) {
               return int(octal / 100) * 64 + int(octal / 10) % 10 * 8 + octal % 10
            }
            { d = value($2) - value($3); if (d > near || -d > near) n++ }
            END { print n + 0 }')
         [ "$bytes" -le $((most * 3)) ] || fail "${picture##*/}: $((bytes)) bytes differ"
      fi
   done
}

for seed in $SEEDS; do
   stream=0
   most=$EXACT
   same native
   same twice --opt dolphin_efb_scale=2
   same depth --opt dolphin_fast_depth_calculation=disabled
   [ "$BACKEND" = gl ] || same colors --opt dolphin_force_true_color=disabled \
      --opt dolphin_efb_emulate_format_changes=enabled
   most=$FAR
   same lighting --opt dolphin_pixel_lighting=enabled
done

# Texture coordinates of more than the 24 bits that the console has
seed=0
most=$EXACT
for chance in 6 7 17; do
   same "large$chance"
done

[ $status -eq 0 ] && echo "shaders: PASS"
exit $status
