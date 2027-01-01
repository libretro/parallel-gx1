#!/bin/sh
# The frontend takes its context away and gives a new one: stutter.c does it
# after every run, and after every third, on gxgen's corpus and its "kept",
# which draws with textures that are no longer in RAM.
#
#    Tools/stutter/resets.sh <core>
#
# What the game drew on the GPU has to be there on the next one: the pictures
# have to be those of a run that kept its context, and as many. It is done with
# the EFB's copies on the GPU and in RAM, at a higher resolution, and with the
# GPU on a thread of its own, where which frames there is a picture of is up to
# the time they take: those there are have to be the same.
#
# And the driver may have no memory for what the core submits, on Vulkan: the
# core has to go on, and wait for nothing that the GPU never got. Nor may there
# be any for textures, buffers and pipelines for a while, as a new context is
# given or the resolution goes up: what is drawn once there is has to be right,
# and no savestate made meanwhile broken.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for each
# that does not. BACKENDS (vulkan gl) is what is run: Vulkan needs a driver,
# for which Mesa's lavapipe will do, and OpenGL is on a context of EGL's with
# no window. By hand, for any change to how a renderer comes up or goes, or to
# what the video code has on the GPU.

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
   -o "$OUT/resets" "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"

DIR=$OUT/resets-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
ln -s "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
for stream in corpus kept; do
   "$OUT/gxgen" "$DIR/$stream.dff" 1 $stream > /dev/null
done

SINGLE=dolphin_main_cpu_thread=disabled
status=0
number=0

# play [arguments]: its pictures in <number>.sums
play() {
   number=$((number + 1))
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   if ! timeout "${LIMIT:-600}" "$OUT/resets" "$CORE" "$DIR/$stream.dff" \
      --backend "$backend" --frames "${FRAMES:-40}" \
      --system "$DIR/system" --save "$DIR/save" --check \
      --opt dolphin_shader_compilation_mode=0 "$@" > "$DIR/$number.txt" 2> "$DIR/$number.log"
   then
      echo "resets: FAIL ($stream $backend $*: the core stopped, or GL has errors;" \
         "see $DIR/$number.log)"
      status=1
   fi
   sed -n 's/^picture .*corpus=\([0-9]*\) .*hash=\(.*\)/\1 \2/p' "$DIR/$number.txt" \
      > "$DIR/$number.sums"
}

same_pictures() {
   case "$*" in
      *$SINGLE*) cmp -s "$plain" "$DIR/$number.sums" ;;
      *) LC_ALL=C sort "$plain" > "$DIR/plain.sorted"
         LC_ALL=C sort "$DIR/$number.sums" | LC_ALL=C join "$DIR/plain.sorted" - \
            > "$DIR/both"
         [ -s "$DIR/both" ] && awk '$2 != $3 { n++ } END { exit n > 0 }' "$DIR/both" ;;
   esac
}

# same [options]: with a new context now and then as without
same() {
   play "$@"
   plain=$DIR/$number.sums
   if [ ! -s "$plain" ]; then
      echo "resets: FAIL ($stream $backend $*: no pictures)"
      status=1
   fi
   for every in 1 3; do
      play "$@" --reset $every
      if ! same_pictures "$@"; then
         echo "resets: FAIL ($stream $backend $* every $every: other pictures;" \
            "see $DIR/$number.txt)"
         status=1
      fi
   done
}

for stream in corpus kept; do
   for backend in $BACKENDS; do
      same --opt $SINGLE
      same --opt $SINGLE --opt dolphin_efb_scale=2
      same --opt $SINGLE --opt dolphin_efb_to_texture=disabled \
         --opt dolphin_defer_efb_copies=enabled
      same --opt dolphin_main_cpu_thread=enabled
   done
done

case " $BACKENDS " in
   *" vulkan "*)
      backend=vulkan
      stream=corpus
      STUTTER_VULKAN=refuse
      export STUTTER_VULKAN
      for options in "" "--opt dolphin_efb_to_texture=disabled" \
         "--opt dolphin_per_queries_enable=enabled"; do
         LIMIT=60 play --opt $SINGLE $options
         if ! grep -q "^vulkan submissions refused=[1-9]" "$DIR/$number.txt"; then
            echo "resets: FAIL (submissions refused $options: see $DIR/$number.txt)"
            status=1
         fi
      done
      unset STUTTER_VULKAN

      stream=textures
      "$OUT/gxgen" "$DIR/textures.dff" 1 textures 4 > /dev/null
      # its first frame so often that the others are new while there is no memory
      "$OUT/gxgen" --hold 22 "$DIR/random.dff" 1 random 7 > /dev/null
      FRAMES=140
      for options in "" "--reset 7" "--opt dolphin_main_cpu_thread=enabled --reset 7" \
         "--opt dolphin_efb_scale=1 --turn dolphin_efb_scale=2" random \
         "random --opt dolphin_shader_compilation_mode=1" \
         "random --opt dolphin_shader_compilation_mode=2"; do
         stream=textures
         case "$options" in random*) stream=random; options=${options#random} ;; esac
         play --opt $SINGLE $options
         sort -u "$DIR/$number.sums" > "$DIR/plain.sorted"
         for every in 1 3; do
            STUTTER_FULL=$every
            export STUTTER_FULL
            LIMIT=300 play --opt $SINGLE $options
            unset STUTTER_FULL
            # from the 20th run to the 40th, and what fails is tried again later
            sed -n 's/^picture frame=\([0-9]*\) corpus=\([0-9]*\) .*hash=\(.*\)/\1 \2 \3/p' \
               "$DIR/$number.txt" | awk '$1 >= 80 { print $2, $3 }' | sort -u > "$DIR/late"
            if ! grep -q "^memory refused=[1-9]" "$DIR/$number.txt" \
               || [ ! -s "$DIR/late" ] || [ -n "$(comm -13 "$DIR/plain.sorted" "$DIR/late")" ]; then
               echo "resets: FAIL ($stream, no memory for one in $every $options:" \
                  "see $DIR/$number.txt)"
               status=1
            fi
         done
      done

      # none for the pipelines the workers build: ubershaders draw what those
      # were for, and every picture is there
      stream=random
      "$OUT/gxgen" --hold 18 "$DIR/random.dff" 1 random 7 > /dev/null
      FRAMES=36
      play --opt $SINGLE --opt dolphin_shader_compilation_mode=2
      plain=$DIR/$number.sums
      STUTTER_FULL=1
      STUTTER_FULL_WORKERS=1
      export STUTTER_FULL STUTTER_FULL_WORKERS
      play --opt $SINGLE --opt dolphin_shader_compilation_mode=2
      unset STUTTER_FULL STUTTER_FULL_WORKERS
      if ! grep -q "^memory refused=[1-9]" "$DIR/$number.txt" || [ ! -s "$plain" ] \
         || ! cmp -s "$plain" "$DIR/$number.sums"; then
         echo "resets: FAIL (no memory for the workers: see $DIR/$number.txt)"
         status=1
      fi

      stream=textures
      # a state saved meanwhile is one that loads, or none
      FRAMES=40
      STUTTER_FULL=1
      export STUTTER_FULL
      play --opt $SINGLE --state-out "$DIR/state" --state-frame 30
      unset STUTTER_FULL
      if [ -s "$DIR/state" ]; then
         play --opt $SINGLE --state-in "$DIR/state" --state-frame 5
      fi
      ;;
esac

[ $status -eq 0 ] && echo "resets: PASS"
exit $status
