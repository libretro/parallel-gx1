#!/bin/sh
# The Direct3D renderers' pictures: the corpus on a device with no window,
# on Direct3D 11 as a frontend of each version of the interface hands the
# device over and as one that clears the context after each picture, on
# Direct3D 12 on each version of its interface, with the options that reach
# the rest of the renderers (multisampling, the bounding box, the queries,
# EFB access and copies to RAM, textures decoded on the GPU, per-pixel
# lighting) and for a temporal upscaler, that Direct3D 12 runs no command list
# early for want of descriptors, that Direct3D 11 waits for no query on a
# device that is lost and that both go on where the device has no memory left,
# with their pictures back once it has, the options changed and the context
# reset meanwhile too, and that a state saved and loaded after each frame, on
# the GPU or in memory, changes no picture. The harness is built for Windows
# with MinGW and run under Wine, on its software devices where there is no GPU.
#
#    [NATIVE=core.so] Tools/stutter/d3dpictures.sh <core.dll> [reference core.dll]
#
# With the core for this system too in NATIVE, what is drawn by chance (gxgen.c)
# is to be the same on Direct3D 12 as there on Vulkan. That goes where Wine's
# Direct3D 12 is on the same driver, as with Mesa's lavapipe for both, and for
# all but copies of depth, whose lowest bits are not.
#
# Exits 0 and prints PASS when every run ends well and presents its
# pictures and, with a reference core, when the pictures are the
# reference's, where it presents any; 1 and FAIL otherwise. FRAMES (60) is
# the runs of each; WINE (wine) runs them and HOSTCC
# (x86_64-w64-mingw32-gcc) builds the harness.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REF=$2
FRAMES=${FRAMES:-60}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-x86_64-w64-mingw32-gcc}
WINE=${WINE:-wine}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core.dll> [reference core.dll]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
if [ -n "$REF" ]; then
   case "$REF" in /*) ;; *) REF=$PWD/$REF ;; esac
fi

mkdir -p "$OUT/wine"
INC="-isystem $ROOT/Externals/libretro-common/include"
INC="$INC -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$HOSTCC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -DHAVE_D3D11 -DHAVE_D3D12 \
   -o "$OUT/stutter-d3d.exe" "$HERE/stutter.c" "$HERE/allocs.c" -ld3d11 -ld3d12
"$OUT/gxgen" "$OUT/corpus.dff" 2 > /dev/null

# Wine with nothing of the caller's environment, and a display if there is
# none
X=
if [ -z "$DISPLAY" ] && command -v xvfb-run > /dev/null; then
   X="xvfb-run -a"
fi

# The stream that is run
STREAM=corpus

# run <core> <name> <renderer> <frontend: v2, v1 or clear> <options>: its
# pictures in <dir>/pictures.txt, how it ended in <dir>/rc.txt
run() {
   core=$1
   rdir="$OUT/d3d-$2"
   api=$3
   mode=$4
   shift 4
   [ "$mode" = v2 ] && mode=
   rm -rf "$rdir"
   mkdir -p "$rdir/system/parallel-gx1" "$rdir/save"
   # links: every run keeps its directory
   ln -s "$ROOT/Data/Sys" "$rdir/system/parallel-gx1/Sys"
   ln -s "$core" "$rdir/core.dll"
   ln -s "$OUT/$STREAM.dff" "$rdir/corpus.dff"
   rc=0
   (cd "$rdir" && env -i HOME="$OUT/wine" PATH="$PATH" DISPLAY="$DISPLAY" \
      WINEPREFIX="$OUT/wine/prefix" WINEDEBUG=-all STUTTER_D3D11=$mode STUTTER_D3D12=$mode \
      ${FULL:+STUTTER_FULL=$FULL} ${WORKERS:+STUTTER_FULL_WORKERS=1} \
      timeout 600 $X "$WINE" "$OUT/stutter-d3d.exe" core.dll corpus.dff --backend "$api" \
      --frames "$FRAMES" --check --system system --save save \
      --opt dolphin_main_cpu_thread=disabled "$@" \
      < /dev/null > run.txt 2> log.txt) || rc=$?
   echo "$rc" > "$rdir/rc.txt"
   grep '^picture ' "$rdir/run.txt" | sed 's/^picture frame=[0-9]* //' > "$rdir/pictures.txt"
}

# a renderer, a frontend and the core options of each run
O="--opt dolphin_"
status=0
n=0
while read -r api frontend options; do
   n=$((n + 1))
   run "$CORE" "$n" "$api" "$frontend" $options
   dir="$OUT/d3d-$n"
   pictures=$(wc -l < "$dir/pictures.txt")
   rc=$(cat "$dir/rc.txt")
   what="$api $frontend $options"
   if [ "$rc" != 0 ]; then
      echo "d3dpictures $what: FAIL (ended with $rc; see $dir)"
      status=1
   elif [ "$pictures" -eq 0 ]; then
      echo "d3dpictures $what: FAIL (no pictures; see $dir)"
      status=1
   elif [ -z "$REF" ]; then
      echo "d3dpictures $what: PASS ($pictures pictures)"
   else
      run "$REF" "$n-ref" "$api" "$frontend" $options
      if cmp -s "$dir/pictures.txt" "$OUT/d3d-$n-ref/pictures.txt"; then
         echo "d3dpictures $what: PASS ($pictures pictures, the reference's)"
      elif [ ! -s "$OUT/d3d-$n-ref/pictures.txt" ]; then
         echo "d3dpictures $what: PASS ($pictures pictures; the reference presents none)"
      else
         echo "d3dpictures $what: FAIL (not the reference's pictures; see $dir)"
         status=1
      fi
   fi
done <<EOF
d3d11 v2
d3d11 v1
d3d11 clear
d3d11 v2 ${O}anti_aliasing=2 ${O}efb_scale=2
d3d11 v2 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
d3d11 v2 ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
d3d11 v2 ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
d3d11 v1 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}anti_aliasing=2
d3d11 clear ${O}bbox_enabled=enabled ${O}gpu_texture_decoding=enabled
d3d12 v2
d3d12 v1
d3d12 v2 ${O}anti_aliasing=2 ${O}efb_scale=2
d3d12 v2 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
d3d12 v2 ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
d3d12 v2 ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
d3d12 v1 ${O}bbox_enabled=enabled ${O}pixel_lighting=enabled ${O}anti_aliasing=2
EOF

# Textures with more sets of samplers than Direct3D 12's heap for a command
# list holds: it has room for a frame's, or the list is run in the middle of it
STREAM=textures
"$OUT/gxgen" "$OUT/textures.dff" 1 textures 4 > /dev/null
FRAMES=81
run "$CORE" heaps d3d12 v2 --warnings
dir="$OUT/d3d-heaps"
if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ]; then
   echo "d3dpictures d3d12 heaps: FAIL (see $dir)"
   status=1
elif grep -q "waiting for temporary" "$dir/log.txt"; then
   echo "d3dpictures d3d12 heaps: FAIL (lists run for want of descriptors; see $dir)"
   status=1
else
   echo "d3dpictures d3d12 heaps: PASS ($(wc -l < "$dir/pictures.txt") pictures)"
fi

# Direct3D 12 has state in its pipelines: once the game has stood still for some
# frames, the ubershaders' for what is mostly drawn with are there, and only
# what the first frame draws with, before that, was made where it is drawn
"$OUT/gxgen" --hold 200 "$OUT/held.dff" 1 copies 3 > /dev/null
STREAM=held
FRAMES=240
run "$CORE" common d3d12 v2 --pace 16 ${O}shader_compilation_mode=2
dir="$OUT/d3d-common"
made=$(sed -n 's/^pipelines made in play=\([0-9]*\) .*/\1/p' "$dir/run.txt")
if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] || [ "${made:-9}" -gt 2 ]; then
   echo "d3dpictures d3d12 common pipelines: FAIL (${made:-?} made in play; see $dir)"
   status=1
else
   echo "d3dpictures d3d12 common pipelines: PASS"
fi

# and when a game goes on to draw with the states it has in other combinations,
# most of those were built ahead of it, the shaders other draws asked for
# meanwhile (tev) or not, and where ubershaders draw everything (mode 1)
while read -r STREAM shaders most; do
   stream=$STREAM
   [ "$stream" = corpus ] && stream=
   "$OUT/gxgen" --hold 120 "$OUT/held-${stream:-corpus}.dff" 1 $stream > /dev/null
   STREAM=held-${stream:-corpus}
   run "$CORE" "combined$stream$shaders" d3d12 v2 --pace 16 \
      ${O}shader_compilation_mode=$shaders
   dir="$OUT/d3d-combined$stream$shaders"
   made=$(sed -n 's/^pipelines made in play=\([0-9]*\) .*/\1/p' "$dir/run.txt")
   what="d3dpictures d3d12 combined states, ${stream:-corpus}, mode $shaders"
   if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] \
      || [ "${made:-999}" -gt "$most" ]; then
      echo "$what: FAIL (${made:-?} made in play; see $dir)"
      status=1
   else
      echo "$what: PASS"
   fi
done << RUNS
corpus 2 40
tev 2 42
corpus 1 64
RUNS
STREAM=textures

# A device that is lost has no more results of queries: they are not waited for
run "$CORE" lost d3d11 lost ${O}per_queries_enable=enabled
dir="$OUT/d3d-lost"
if [ "$(cat "$dir/rc.txt")" != 0 ] || ! grep -q "^d3d11 results lost=[1-9]" "$dir/run.txt"; then
   echo "d3dpictures d3d11 lost: FAIL (see $dir)"
   status=1
else
   echo "d3dpictures d3d11 lost: PASS"
fi

# No memory for what is made from the 20th run to the 40th: what fails is tried
# again later, and the pictures are then the ones there would have been
FRAMES=110
"$OUT/gxgen" "$OUT/random.dff" 1 random 7 > /dev/null
while read -r api STREAM options; do
   what="$api $STREAM${options:+ $options}"
   options="${O}shader_compilation_mode=0 $options"
   run "$CORE" memory "$api" v2 $options
   dir="$OUT/d3d-memory"
   if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ]; then
      echo "d3dpictures $what: FAIL (see $dir)"
      status=1
      continue
   fi
   sort -u "$dir/pictures.txt" > "$OUT/d3d-plain.txt"
   for FULL in 1 4; do
      run "$CORE" "full$FULL" "$api" v2 $options
      dir="$OUT/d3d-full$FULL"
      sed -n 's/^picture frame=\([0-9]*\) /\1 /p' "$dir/run.txt" \
         | awk '$1 >= 80 { print $2, $3, $4 }' | sort -u > "$dir/late.txt"
      if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/late.txt" ] \
         || ! grep -q "^memory refused=[1-9]" "$dir/run.txt" \
         || [ -n "$(comm -13 "$OUT/d3d-plain.txt" "$dir/late.txt")" ]; then
         echo "d3dpictures $what, no memory for one in $FULL: FAIL (see $dir)"
         status=1
      else
         echo "d3dpictures $what, no memory for one in $FULL: PASS"
      fi
   done
   FULL=
done <<EOF
d3d11 textures
d3d11 textures --reset 7
d3d11 random ${O}efb_scale=1 --turn dolphin_efb_scale=2
d3d12 textures
d3d12 textures --reset 7
d3d12 random ${O}efb_scale=1 --turn dolphin_efb_scale=2
EOF

# No memory for the pipelines the workers build: ubershaders draw what those
# were for, made where they are drawn, and every picture is there
"$OUT/gxgen" --hold 18 "$OUT/held-random.dff" 1 random 7 > /dev/null
STREAM=held-random
FRAMES=36
for shaders in 1 2; do
   run "$CORE" ahead d3d12 v2 --pace 16 ${O}shader_compilation_mode=$shaders
   FULL=1
   WORKERS=1
   run "$CORE" ahead-full$shaders d3d12 v2 --pace 16 ${O}shader_compilation_mode=$shaders
   FULL=
   WORKERS=
   dir="$OUT/d3d-ahead-full$shaders"
   what="d3dpictures d3d12, mode $shaders, no memory for the workers"
   if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] \
         || ! grep -q "^memory refused=[1-9]" "$dir/run.txt" \
         || ! cmp -s "$dir/pictures.txt" "$OUT/d3d-ahead/pictures.txt"; then
      echo "$what: FAIL (see $dir)"
      status=1
   else
      echo "$what: PASS"
   fi
done

# A temporal upscaler asked for has every target made again at its size while the
# old ones may still be bound; the ubershaders draw what the others do
STREAM=motion
"$OUT/gxgen" "$OUT/motion.dff" 1 motion 20 > /dev/null
FRAMES=16
for shaders in 0 1; do
   run "$CORE" "upscaler$shaders" d3d12 v2 --upscaler 1280x960 ${O}shader_compilation_mode=$shaders
   dir="$OUT/d3d-upscaler$shaders"
   if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] \
         || ! cmp -s "$dir/pictures.txt" "$OUT/d3d-upscaler0/pictures.txt"; then
      echo "d3dpictures d3d12 upscaler, shaders $shaders: FAIL (see $dir)"
      status=1
   else
      pictures=$(wc -l < "$dir/pictures.txt")
      echo "d3dpictures d3d12 upscaler, shaders $shaders: PASS ($pictures pictures)"
   fi
done

# The bounding box turned on and off in play is another root signature, which
# the ubershaders' pipelines are made with again at once: the pictures stay
# what they are
STREAM=random
FRAMES=24
O1="${O}bbox_enabled=disabled ${O}shader_compilation_mode=1"
run "$CORE" bbox-off d3d12 v2 $O1
run "$CORE" bbox d3d12 v2 $O1 --turn dolphin_bbox_enabled=enabled
dir="$OUT/d3d-bbox"
if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] \
      || ! cmp -s "$dir/pictures.txt" "$OUT/d3d-bbox-off/pictures.txt"; then
   echo "d3dpictures d3d12 bounding box in play: FAIL (see $dir)"
   status=1
else
   echo "d3dpictures d3d12 bounding box in play: PASS"
fi

# A state after each run changes no picture, and with a run in between that is
# taken back they are those of a log without its frame (ahead.sh)
FRAMES=40
"$OUT/gxgen" "$OUT/kept.dff" 1 kept > /dev/null
"$OUT/gxgen" --without 4 "$OUT/without.dff" 1 kept > /dev/null
for api in d3d11 d3d12; do
   for options in "" "${O}efb_to_texture=disabled"; do
      for back in 0 1; do
         STREAM=kept
         [ $back = 0 ] || STREAM=without
         run "$CORE" "states-plain" "$api" v2 ${O}shader_compilation_mode=0 $options
         STREAM=kept
         for managed in "" --ahead-managed; do
            run "$CORE" states "$api" v2 ${O}shader_compilation_mode=0 $options \
               --ahead 3 --ahead-back $back $managed
            dir="$OUT/d3d-states"
            what="$api states, $back taken back${managed:+, on the GPU}${options:+ $options}"
            if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/pictures.txt" ] \
                  || ! grep -q "^ahead_failed 0" "$dir/run.txt" \
                  || ! cmp -s "$dir/pictures.txt" "$OUT/d3d-states-plain/pictures.txt"; then
               echo "d3dpictures $what: FAIL (see $dir)"
               status=1
            else
               echo "d3dpictures $what: PASS"
            fi
         done
      done
   done
done

if [ -n "$NATIVE" ]; then
   case "$NATIVE" in /*) ;; *) NATIVE=$PWD/$NATIVE ;; esac
   $CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $INC \
      -o "$OUT/stutter-native" "$HERE/stutter.c" "$HERE/allocs.c" -ldl -lpthread
   FRAMES=16
   for STREAM in random tev pixels textures xfb fields; do
      "$OUT/gxgen" "$OUT/$STREAM.dff" 1 "$STREAM" 5 > /dev/null
      run "$CORE" "$STREAM" d3d12 v2 ${O}shader_compilation_mode=0
      dir="$OUT/d3d-$STREAM"
      # its settings are the ones the other run began with
      rm -rf "$dir/save" && mkdir "$dir/save"
      timeout 600 "$OUT/stutter-native" "$NATIVE" "$dir/corpus.dff" --backend vulkan \
         --frames "$FRAMES" --check --system "$dir/system" --save "$dir/save" \
         --opt dolphin_main_cpu_thread=disabled ${O}shader_compilation_mode=0 \
         < /dev/null 2> "$dir/native.log" | sed -n 's/^picture frame=[0-9]* //p' \
         > "$dir/native.txt"
      tr -d '\r' < "$dir/pictures.txt" > "$dir/unix.txt"
      if [ "$(cat "$dir/rc.txt")" != 0 ] || [ ! -s "$dir/unix.txt" ] \
            || ! cmp -s "$dir/unix.txt" "$dir/native.txt"; then
         echo "d3dpictures d3d12 as vulkan, $STREAM: FAIL (see $dir)"
         status=1
      else
         echo "d3dpictures d3d12 as vulkan, $STREAM: PASS"
      fi
   done
fi
exit $status
