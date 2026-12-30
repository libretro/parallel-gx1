#!/bin/sh
# What the Vulkan renderer records has to be what Vulkan allows: runs streams
# of gxgen's, the program of readback.c, savestates, run-ahead, options that
# change in play and the temporal upscaler's pictures under Khronos' validation
# layer, which also checks that nothing reads or writes memory without a
# barrier after what wrote it. A driver may get away with that, and Mesa's
# lavapipe always does, so pictures don't show it.
#
#    [SEED=1] [RUNS="copies readback ..."] Tools/stutter/validate.sh <core>
#
# Prints PASS, or how many messages of each kind a run had, and exits 1. It
# needs the layer (Debian's vulkan-validationlayers) and a driver. OUT is where
# it builds and writes; each time it runs it makes a directory of its own in
# OUT, and leaves it there. By hand, for any change to VideoBackends/Vulkan or
# to when a backend's textures, copies and queries are used.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
SEED=${SEED:-1}
RUNS=${RUNS:-corpus textures copies vertices tev pixels shapes xfb fields readback states}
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
   -o "$OUT/validate$EXE" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen$EXE" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -O2 \
   -o "$OUT/readback$EXE" "$HERE/readback.c"

DIR=$(mktemp -d "$OUT/validate.XXXXXX")
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"

cat > "$DIR/layer.txt" <<'EOF'
khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG
khronos_validation.report_flags = error,warn
khronos_validation.enables = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
khronos_validation.validate_sync = true
khronos_validation.sync_queue_submit = true
khronos_validation.enable_message_limit = true
khronos_validation.duplicate_message_limit = 20
EOF
VK_LAYER_SETTINGS_PATH=$DIR/layer.txt
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
VK_LOADER_DEBUG=layer
export VK_LAYER_SETTINGS_PATH VK_INSTANCE_LAYERS VK_LOADER_DEBUG

status=0
number=0
D=--opt\ dolphin_

# valid <what it is> <file> [arguments]: a run without a message
valid() {
   number=$((number + 1))
   title=$1
   file=$DIR/$2
   run=$DIR/$number
   shift 2
   mkdir -p "$run/cache"
   # The layer keeps a list of the shaders it has seen, and says nothing of one a second time: a
   # list for each run
   XDG_CACHE_HOME=$run/cache
   export XDG_CACHE_HOME
   if ! timeout 900 "$OUT/validate$EXE" "$CORE" "$file" --backend vulkan --frames 70 \
      --system "$DIR/system" --save "$run" --opt dolphin_main_cpu_thread=disabled \
      --opt dolphin_shader_compilation_mode=0 --opt dolphin_disable_copy_filter=disabled "$@" \
      > "$run.txt" 2> "$run.log"
   then
      echo "validate $title: FAIL (the core stopped; see $run.log)"
      status=1
   fi
   # else nothing was checked
   if ! grep -aq 'Insert instance layer "VK_LAYER_KHRONOS_validation"' "$run.log"; then
      echo "validate $title: FAIL (without the validation layer; see $run.log)"
      status=1
   fi
   grep -ahoE "(VUID|SYNC|UNASSIGNED)-[A-Za-z0-9_-]*" "$run.txt" "$run.log" \
      | sort | uniq -c > "$run.kinds" || true
   if [ -s "$run.kinds" ]; then
      echo "validate $title: FAIL (see $run.log and $run.txt)"
      cat "$run.kinds"
      status=1
   fi
}

for what in $RUNS; do
   case "$what" in
      # few rounds: the layer looks at every submission since the last wait again
      readback) "$OUT/readback$EXE" "$DIR/readback.dol" "$SEED" 12 > /dev/null ;;
      corpus | states) "$OUT/gxgen$EXE" "$DIR/$what.dff" 1 > /dev/null ;;
      *) "$OUT/gxgen$EXE" "$DIR/$what.dff" 1 "$what" "$SEED" > /dev/null ;;
   esac
   case "$what" in
      readback)
         A="${D}efb_access_enable=enabled ${D}bbox_enabled=enabled ${D}per_queries_enable=enabled"
         A="$A ${D}efb_emulate_format_changes=enabled --frames 200"
         valid "$what" readback.dol $A
         valid "$what, tiles at 2x" readback.dol $A ${D}efb_access_tile_size=32 ${D}efb_scale=2
         valid "$what, dual core and MSAA" readback.dol $A ${D}main_cpu_thread=enabled \
            ${D}anti_aliasing=2
         valid "$what in stereo" readback.dol $A ${D}vr_mode=stereo
         continue
         ;;
      states)
         valid "a state saved" states.dff --state-frame 30 --state-out "$DIR/state"
         valid "a state loaded" states.dff --state-in "$DIR/state"
         valid "a state loaded at 2x" states.dff --state-in "$DIR/state" ${D}efb_scale=2
         valid "run-ahead" states.dff --ahead 2 --frames 40
         valid "the upscaler" states.dff --upscaler 1280x960
         valid "the upscaler and ubershaders" states.dff --upscaler 1280x960 \
            ${D}shader_compilation_mode=1
         # on a device without geometry shaders
         STUTTER_VULKAN=plain
         export STUTTER_VULKAN
         valid "no geometry shaders" states.dff
         valid "no geometry shaders, the upscaler" states.dff --upscaler 1280x960
         valid "no geometry shaders, the upscaler and ubershaders with MSAA" states.dff \
            --upscaler 1280x960 ${D}shader_compilation_mode=1 ${D}anti_aliasing=2
         valid "no geometry shaders, stereo with MSAA" states.dff ${D}vr_mode=stereo \
            ${D}anti_aliasing=2
         unset STUTTER_VULKAN
         valid "options in play" states.dff ${D}efb_scale=1 --turn dolphin_efb_scale=2 \
            ${D}anti_aliasing=0 --turn dolphin_anti_aliasing=2
         continue
         ;;
   esac
   valid "$what" "$what.dff"
   valid "$what, dual core" "$what.dff" ${D}main_cpu_thread=enabled
   valid "$what, ubershaders at 2x with MSAA" "$what.dff" ${D}shader_compilation_mode=1 \
      ${D}efb_scale=2 ${D}anti_aliasing=2
   valid "$what in stereo" "$what.dff" ${D}vr_mode=stereo
   valid "$what in stereo, ubershaders with MSAA" "$what.dff" ${D}vr_mode=stereo \
      ${D}shader_compilation_mode=1 ${D}anti_aliasing=2
   case "$what" in
      corpus)
         # 4x, the one count of samples that every driver has
         valid "$what with SSAA" "$what.dff" ${D}anti_aliasing=5
         valid "$what in stereo, ubershaders with SSAA" "$what.dff" ${D}vr_mode=stereo \
            ${D}shader_compilation_mode=1 ${D}anti_aliasing=5
         ;;
      copies | xfb | fields)
         valid "$what through RAM" "$what.dff" ${D}efb_to_texture=disabled \
            ${D}xfb_to_texture_enable=disabled ${D}force_progressive=disabled
         valid "$what through RAM at once" "$what.dff" ${D}efb_to_texture=disabled \
            ${D}xfb_to_texture_enable=disabled ${D}defer_efb_copies=disabled
         ;;
      textures)
         valid "$what decoded on the GPU" "$what.dff" ${D}gpu_texture_decoding=enabled
         ;;
   esac
done

[ $status = 0 ] && echo "validate: PASS"
exit $status
