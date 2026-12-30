#!/bin/sh
# Data races between the core's threads: a core built with the thread
# sanitizer plays the corpus and a FIFO log in dual core, on the software
# renderer and on Vulkan (Mesa's lavapipe will do), with settings that change
# while it runs, and on Vulkan with a headset too. Then frontend.c changes
# discs, saves and loads states, runs a second game and changes every option by
# chance, with each CPU core among them, while a program runs. adapters.sh then
# has each adapter with a network at work.
#
#    make SANITIZER=thread TARGET=stutter-out/tsan.so
#    Tools/stutter/races.sh stutter-out/tsan.so
#
# Exits 0 and prints PASS when nothing is reported in the core's code, 1 and
# the places otherwise. BACKENDS (software vulkan), FRAMES (60) and ROUNDS
# (12, of options) are what is run. Linux with GCC. By hand, for any change to what two threads share.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FRAMES=${FRAMES:-60}
BACKENDS=${BACKENDS:-software vulkan}
ROUNDS=${ROUNDS:-12}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core built with SANITIZER=thread>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
INC="-isystem $ROOT/Externals/libretro-common/include -isystem $ROOT/Externals/Vulkan-Headers/include"
# the sanitizer has the heap to itself
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $INC \
   -o "$OUT/races" "$HERE/stutter.c" "$HERE/allocs.c" -ldl -lpthread
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/fifolog" "$HERE/fifolog.c"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/frontend" "$HERE/frontend.c" -ldl

DIR=$OUT/races.d
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1" "$DIR/save"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/gxgen" "$DIR/corpus.dff" 2 > /dev/null
"$OUT/fifolog" make plain "$DIR/plain.dff"
"$OUT/frontend" "$DIR/loop.dol"

LIB=$($CC -print-file-name=libtsan.so)
# the memory accesses that fault are the core's own to handle
export TSAN_OPTIONS="handle_segv=0:allow_user_segv_handler=1:report_signal_unsafe=0:exitcode=0:history_size=4"

status=0

# check <name> <what> <result>: what the sanitizer said in <name>.log
check() {
   if [ "$3" -ne 0 ]; then
      echo "races: FAIL ($2: the core stopped; see $1.log)"
      status=1
   fi
   sed -n 's/ (BuildId.*//; s/^SUMMARY: ThreadSanitizer: //p' "$1.log" |
      grep -F -e Source/ -e libretro-common/ -e "$(basename "$CORE")+" | sort | uniq -c > "$1.found" || true
   if [ -s "$1.found" ]; then
      echo "races: FAIL ($2; see $1.log)"
      cat "$1.found"
      status=1
   fi
}

for backend in $BACKENDS; do
   for log in corpus plain headset; do
      name=$DIR/$log-$backend
      result=0
      vr=
      if [ $log = headset ]; then
         # the head turns with every run, and the camera comes and goes
         [ "$backend" = vulkan ] || continue
         cp "$DIR/corpus.dff" "$DIR/headset.dff"
         vr="--headset 0.01 --opt dolphin_vr_mode=immersive --turn dolphin_vr_mode=disabled"
      fi
      LD_PRELOAD=$LIB timeout 600 "$OUT/races" "$CORE" "$DIR/$log.dff" --backend "$backend" \
         --frames "$FRAMES" --system "$DIR/system" --save "$DIR/save" $vr \
         --opt dolphin_main_cpu_thread=enabled \
         --opt dolphin_efb_access_enable=enabled --turn dolphin_efb_access_enable=disabled \
         --opt dolphin_bbox_enabled=enabled --turn dolphin_bbox_enabled=disabled \
         --opt dolphin_efb_scale=1 --turn dolphin_efb_scale=2 \
         --opt dolphin_force_true_color=enabled --turn dolphin_force_true_color=disabled \
         --opt dolphin_immediate_xfb=disabled --turn dolphin_immediate_xfb=enabled \
         > "$name.txt" 2> "$name.log" || result=$?
      check "$name" "$log, $backend" $result
   done
done

run_frontend() { # its arguments
   name=$DIR/frontend-$(echo "$*" | tr ' ' '-')
   result=0
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   (cd "$DIR" && LD_PRELOAD=$LIB timeout 600 "$OUT/frontend" "$CORE" loop.dol "$DIR/system" \
      "$DIR/save" "$@") > "$name.txt" 2> "$name.log" || result=$?
   check "$name" "$*" $result
}
for what in disks states second-game; do
   run_frontend $what
done
i=1
while [ $i -le "$ROUNDS" ]; do
   run_frontend options $i
   i=$((i + 1))
done

RUN="env LD_PRELOAD=$LIB" OUT=$OUT CC=$CC sh "$HERE/adapters.sh" "$CORE" || status=1
for log in "$OUT"/adapters-run/*.log; do
   name=${log%.log}
   check "$name" "$(basename "$name")" 0
done

[ $status -ne 0 ] || echo "races: PASS"
exit $status
