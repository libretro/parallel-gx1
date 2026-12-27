#!/bin/sh
# Textures are drawn as the software renderer draws them: gxgen.c makes
# frames of rectangles with a texture each, set by chance (the formats, the
# palettes, the sizes, the wrap modes, the filters, the levels), stutter.c
# plays them on it and on Vulkan, and texdiff.c compares the pictures.
#
#    Tools/stutter/textures.sh <core>
#
# On Vulkan it is with the textures decoded on the CPU, on the GPU and with
# the shaders sampling them by themselves. With BACKEND=gl it is on OpenGL,
# on a context of EGL's with no window.
#
# Exits 0 and prints PASS when every rectangle is the same, 1 and a FAIL line
# for each run where one is not. SEEDS (1 7) are the runs of chance. Each time
# it runs it makes a directory of its own in OUT, and leaves it there: some
# 400 MB of pictures a seed. Vulkan needs a driver, for which Mesa's lavapipe
# will do. By hand, for any change to the texture cache, to the texture
# decoders or to how the shaders sample.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
SEEDS=${SEEDS:-1 7}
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
   run=$DIR/$seed-$1
   backend=$2
   shift 2
   mkdir -p "$run" "$run-save"
   timeout 600 "$OUT/textures$EXE" "$CORE" "$DIR/$seed.dff" --backend "$backend" --frames 70 \
      --system "$DIR/system" --save "$run-save" --check --pictures "$run" "$@" \
      --opt dolphin_main_cpu_thread=disabled --opt dolphin_shader_compilation_mode=0 \
      > "$run.txt" 2> "$run.log" || echo "the core stopped" >> "$run.log"
}

# same <name> [arguments]: as the software renderer's
same() {
   what=$1
   shift
   play "$what" "$BACKEND" "$@" --opt dolphin_efb_emulate_format_changes=enabled \
      --opt dolphin_force_true_color=disabled
   "$OUT/texdiff$EXE" "$DIR/$seed-$what" "$DIR/$seed-software" > "$DIR/$seed-$what.diff" || true
   if ! grep -q "^frames=64 different=0" "$DIR/$seed-$what.diff"; then
      echo "textures $what: FAIL ($(tail -n 1 "$DIR/$seed-$what.diff"); see $DIR/$seed-$what.diff)"
      status=1
   fi
}

for seed in $SEEDS; do
   "$OUT/gxgen$EXE" "$DIR/$seed.dff" 1 textures "$seed" > /dev/null
   play software software
   same cpu --opt dolphin_gpu_texture_decoding=disabled
   same gpu --opt dolphin_gpu_texture_decoding=enabled
   same sampled --opt dolphin_fast_texture_sampling=disabled
done

[ $status -eq 0 ] && echo "textures: PASS"
exit $status
