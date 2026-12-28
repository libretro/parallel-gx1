#!/bin/sh
# Textures are drawn as the software renderer draws them: gxgen.c makes
# frames of rectangles with a texture each, set by chance (the formats, the
# palettes, the sizes, the wrap modes, the filters, the levels), stutter.c
# plays them on it and on Vulkan, and texdiff.c compares the pictures. Then
# the same with textures that are copies of parts of the EFB, with meshes
# whose vertices, matrices, lights and texture coordinates are set by chance,
# with cells whose TEV stages, indirect textures, depth textures, fog and tests
# are, with cells over one another whose blending is, with primitives whose
# viewport, scissor, culling and widths are, and with copies to the XFB whose
# scale, filter and gamma are, shown or read back from RAM. Last, which lines
# the fields of an interlaced picture are of.
#
#    Tools/stutter/textures.sh <core>
#
# On Vulkan it is with the textures decoded on the CPU, on the GPU and with
# the shaders sampling them by themselves; the copies stay on the GPU, or go
# through RAM; the meshes and the cells go through each draw's own shaders and
# through the ubershaders. With BACKEND=gl it is on OpenGL, on a context of
# EGL's with no window.
#
# Exits 0 and prints PASS when every rectangle is the same, 1 and a FAIL line
# for each run where one is not. STREAMS (textures copies vertices tev pixels
# shapes xfb fields) are what is drawn, and SEEDS (1 7) the runs of chance. Each
# time it runs it makes a directory of its own in OUT, and leaves it there: some
# 2200 MB of pictures a seed. Vulkan needs a driver, for which Mesa's lavapipe will do.
# By hand, for any change to the texture cache, to the texture decoders, to how
# the shaders sample or to what they do with vertices, lights, lines and points,
# the TEV's stages and what is in the EFB. The dither's steps are too small for
# it to see.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
SEEDS=${SEEDS:-1 7}
STREAMS=${STREAMS:-textures copies vertices tev pixels shapes xfb fields}
BACKEND=${BACKEND:-vulkan}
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
   -o "$OUT/textures$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen$EXE" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/texdiff$EXE" "$HERE/texdiff.c"

DIR=$(mktemp -d "$OUT/textures.XXXXXX")
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"

status=0

# play <name> <backend> [arguments]: the pictures of the stream in <name>
play() {
   run=$DIR/$seed-$stream-$1
   backend=$2
   shift 2
   mkdir -p "$run" "$run-save"
   timeout 600 "$OUT/textures$EXE" "$CORE" "$DIR/$seed-$stream.dff" --backend "$backend" \
      --frames 70 --system "$DIR/system" --save "$run-save" --check --pictures "$run" \
      --opt dolphin_main_cpu_thread=disabled --opt dolphin_shader_compilation_mode=0 "$@" \
      > "$run.txt" 2> "$run.log" || echo "the core stopped" >> "$run.log"
}

# same <name> [arguments]: as the software renderer's
same() {
   what=$1
   shift
   play "$what" "$BACKEND" "$@" --opt dolphin_efb_emulate_format_changes=enabled \
      --opt dolphin_force_true_color=disabled
   diff=$DIR/$seed-$stream-$what.diff
   "$OUT/texdiff$EXE" "$DIR/$seed-$stream-$what" "$DIR/$seed-$stream-software" > "$diff" || true
   if ! grep -q "^frames=64 different=0" "$diff"; then
      echo "textures $stream $what: FAIL ($(tail -n 1 "$diff"); see $diff)"
      status=1
   fi
}

# begin <what> [arguments]: the software renderer's pictures of a stream of gxgen's
begin() {
   stream=$1
   shift
   "$OUT/gxgen$EXE" "$DIR/$seed-$stream.dff" 1 "$stream" "$seed" > /dev/null
   play software software "$@"
}

for seed in $SEEDS; do
   for what in $STREAMS; do
      # what the software renderer has an option for too
      case "$what" in
         xfb) both="--opt dolphin_disable_copy_filter=disabled" ;;
         fields) both="--opt dolphin_force_progressive=disabled" ;;
         *) both= ;;
      esac
      begin "$what" $both
      case "$stream" in
         textures)
            same cpu --opt dolphin_gpu_texture_decoding=disabled
            same gpu --opt dolphin_gpu_texture_decoding=enabled
            same sampled --opt dolphin_fast_texture_sampling=disabled
            ;;
         copies)
            same kept --opt dolphin_disable_copy_filter=disabled
            same ram --opt dolphin_disable_copy_filter=disabled \
               --opt dolphin_efb_to_texture=disabled --opt dolphin_defer_efb_copies=disabled
            ;;
         vertices | tev | pixels | shapes)
            same own
            same uber --opt dolphin_shader_compilation_mode=1
            ;;
         xfb)
            same ram $both --opt dolphin_xfb_to_texture_enable=disabled
            ;;
         fields)
            same kept $both
            same ram $both --opt dolphin_xfb_to_texture_enable=disabled
            ;;
      esac
   done
done

[ $status -eq 0 ] && echo "textures: PASS"
exit $status
