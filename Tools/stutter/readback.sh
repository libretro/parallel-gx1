#!/bin/sh
# What the CPU reads back from the GPU has to be what the software renderer
# gives it: pixels of the EFB and their depths, those it writes itself, the
# bounding box, the pixel engine's counters, and what was drawn with textures
# that changed since. readback.c makes a program that draws what is set by chance
# and reads them, in each format of the EFB's pixels and with one read as another.
#
#    [SEEDS="1 7"] [BACKEND=vulkan|gl] Tools/stutter/readback.sh <core>
#
# Prints PASS, or what differs, and exits 1. OUT is where it builds and writes;
# each time it runs it makes a directory of its own in OUT, and leaves it there:
# some 450 MB a seed. By hand, for any change to the EFB's accesses, to the
# bounding box, to the queries, to when what is gathered is drawn or to when
# textures are filled.
#
# With OpenGL it has to keep no error of the core's calls either, nor to be read
# without the barrier for what shaders wrote.
#
# A frontend that runs ahead, and takes a frame back after each, changes nothing
# of it: a state has all there was.
#
# OpenGL ES counts only whether any pixel was drawn: its counters differ.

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
   -o "$OUT/reads$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -O2 \
   -o "$OUT/readback$EXE" "$HERE/readback.c"

DIR=$(mktemp -d "$OUT/readback.XXXXXX")
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"

status=0

# play <name> <program> <backend> [arguments]: main RAM at the end in <name>.ram
play() {
   run=$DIR/$seed-$1
   program=$DIR/$seed-$2.dol
   backend=$3
   shift 3
   mkdir -p "$run-save"
   timeout 600 "$OUT/reads$EXE" "$CORE" "$program" --backend "$backend" --frames 200 \
      --ram "$run.ram" --system "$DIR/system" --save "$run-save" \
      --opt dolphin_main_cpu_thread=disabled --opt dolphin_shader_compilation_mode=0 \
      --opt dolphin_efb_access_enable=enabled --opt dolphin_bbox_enabled=enabled \
      --opt dolphin_per_queries_enable=enabled --opt dolphin_force_true_color=disabled \
      --opt dolphin_efb_emulate_format_changes=enabled "$@" \
      > "$run.txt" 2> "$run.log" || echo "the core stopped" >> "$run.log"
}

# same <name> <program> <backend> [arguments]: reads what the software renderer gives
same() {
   what=$1
   play "$@"
   diff=$DIR/$seed-$what.diff
   if ! "$OUT/readback$EXE" "$DIR/$seed-$what.ram" "$DIR/$seed-software.ram" -v > "$diff" 2>&1
   then
      echo "readback $seed $what: FAIL ($(tail -n 1 "$diff"); see $diff)"
      status=1
   elif grep -q "^gl errors=[1-9]" "$DIR/$seed-$what.txt"; then
      echo "readback $seed $what: FAIL ($(grep "^gl errors" "$DIR/$seed-$what.txt"); see" \
         "$DIR/$seed-$what.log)"
      status=1
   fi
}

for seed in $SEEDS; do
   "$OUT/readback$EXE" "$DIR/$seed-drawn.dol" "$seed" > /dev/null
   "$OUT/readback$EXE" "$DIR/$seed-idle.dol" "$seed" 48 idle > /dev/null
   play software drawn software
   same software-idle idle software
   same software-dual drawn software --opt dolphin_main_cpu_thread=enabled
   same software-ahead drawn software --ahead 3
   same own drawn "$BACKEND"
   same idle idle "$BACKEND"
   same dual drawn "$BACKEND" --opt dolphin_main_cpu_thread=enabled
   same ahead drawn "$BACKEND" --ahead 3
   same ahead-held drawn "$BACKEND" --ahead 3 --ahead-managed
   same ahead-dual drawn "$BACKEND" --ahead 3 --opt dolphin_main_cpu_thread=enabled
   same uber drawn "$BACKEND" --opt dolphin_shader_compilation_mode=1
   same pixels drawn "$BACKEND" --opt dolphin_efb_access_tile_size=1
   same deferred drawn "$BACKEND" --opt dolphin_efb_access_defer_invalidation=enabled
   same decoded drawn "$BACKEND" --opt dolphin_gpu_texture_decoding=disabled
   same true drawn "$BACKEND" --opt dolphin_force_true_color=enabled
   same scaled drawn "$BACKEND" --opt dolphin_efb_scale=2
   same smooth drawn "$BACKEND" --opt dolphin_anti_aliasing=2
   same stereo drawn "$BACKEND" --opt dolphin_vr_mode=stereo
done

[ $status = 0 ] && echo "readback: PASS"
exit $status
