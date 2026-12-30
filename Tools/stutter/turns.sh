#!/bin/sh
# Options changed while the game runs: stutter.c turns each to its other value
# and back every five runs, on gxgen's corpus. What makes the renderer decode its
# textures again is turned on its "kept" too, some of whose are not in RAM by then.
#
#    Tools/stutter/turns.sh <core>
#
# A picture has to be that of a run that had the one value or the other from the
# start, in its size too, and where the two differ there have to be some of the
# second: the option did something. A new resolution takes two pictures a turn.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for each
# that does not. BACKENDS (vulkan gl) is what is run: Vulkan needs a driver,
# for which Mesa's lavapipe will do, and OpenGL is on a context of EGL's with
# no window. By hand, for any change to which options are live, to what a change
# of the settings makes anew, or to the outputs.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
BACKENDS=${BACKENDS:-vulkan gl}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
EGL=
LIBS="-ldl -lpthread"
case " $BACKENDS " in *" gl "*) EGL=-DHAVE_EGL; LIBS="$LIBS -lEGL" ;; esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $EGL \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -isystem "$ROOT/Externals/Vulkan-Headers/include" \
   -o "$OUT/turns" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"

DIR=$OUT/turns-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/gxgen" "$DIR/corpus.dff" 1 > /dev/null
"$OUT/gxgen" "$DIR/kept.dff" 1 kept > /dev/null

status=0

# play <name> [options]: its pictures in <name>.sums, by the run, with their sizes
play() {
   name=$1
   shift
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   if ! timeout 600 "$OUT/turns" "$CORE" "$DIR/$stream.dff" --backend "$backend" --frames 24 \
      --system "$DIR/system" --save "$DIR/save" --check --opt dolphin_main_cpu_thread=disabled \
      "$@" > "$DIR/$name.txt" 2> "$DIR/$name.log"
   then
      echo "turns: FAIL ($backend $*: the core stopped, or GL has errors; see $DIR/$name.log)"
      status=1
   fi
   sed -n 's/^picture frame=\([0-9]*\) .*size=\(.*\) hash=\(.*\)/\1 \2-\3/p' "$DIR/$name.txt" \
      > "$DIR/$name.sums"
}

# turn <option> <first value> <second value> <pictures that may be neither's>
turn() {
   mode="--opt dolphin_shader_compilation_mode=0"
   play first $mode --opt "$1=$2"
   play second $mode --opt "$1=$3"
   play turned $mode --opt "$1=$2" --turn "$1=$3"
   if ! awk -v most="$4" '
      FILENAME ~ /first.sums$/ { first[$1] = $2; next }
      FILENAME ~ /second.sums$/ { second[$1] = $2; next }
      {
         n++
         if ($2 == second[$1] && $2 != first[$1])
            seen++
         else if ($2 != first[$1])
            odd++
         if (first[$1] != second[$1])
            differ++
      }
      END { exit !(n > 0 && odd <= most && (!differ || seen > 0)) }' \
      "$DIR/first.sums" "$DIR/second.sums" "$DIR/turned.sums"
   then
      echo "turns: FAIL ($backend $1 from $2 to $3 and back; see $DIR/turned.txt)"
      status=1
   fi
}

for backend in $BACKENDS; do
   stream=corpus
   turn dolphin_crop_overscan disabled enabled 0
   turn dolphin_crop_overscan enabled disabled 0
   turn dolphin_efb_scale 1 2 8
   turn dolphin_vr_mode disabled stereo 4
   turn dolphin_anti_aliasing 0 2 0
   turn dolphin_anti_aliasing 5 1 0
   turn dolphin_force_progressive enabled disabled 0
   turn dolphin_shader_compilation_mode 0 1 0
   turn dolphin_shader_compilation_mode 0 2 0
   turn dolphin_pixel_lighting disabled enabled 0
   turn dolphin_fast_depth_calculation enabled disabled 0
   turn dolphin_per_queries_enable disabled enabled 0
   turn dolphin_gpu_texture_decoding disabled enabled 0
   stream=kept
   turn dolphin_gpu_texture_decoding disabled enabled 0
   turn dolphin_texture_cache_accuracy 128 0 0
   turn dolphin_load_custom_textures disabled enabled 0
   turn dolphin_mipmap_detection disabled enabled 0
done

[ $status -eq 0 ] && echo "turns: PASS"
exit $status
