#!/bin/sh
# The OpenGL renderer's pictures: the corpus on a context of EGL's with no
# window (Mesa's, in software where there is no GPU), at the highest
# version the driver has, at 3.3 and on OpenGL ES, as it is and with the
# options that reach the rest of the renderer (multisampling, the bounding
# box, the queries, EFB access and copies to RAM, textures decoded on the
# GPU).
#
#    Tools/stutter/glpictures.sh <core> [reference core]
#
# Exits 0 and prints PASS when every run presents its pictures and GL keeps
# no error of the core's calls, taking the renderer down included, none of them
# reads what a shader wrote without the barrier for it, it goes on where there is
# no memory left with its pictures back once there is, and,
# with a reference core, when the pictures are the reference's; 1 and FAIL
# otherwise. FRAMES (100) is the runs of each.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REF=$2
FRAMES=${FRAMES:-100}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [reference core]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
if [ -n "$REF" ]; then
   case "$REF" in /*) ;; *) REF=$PWD/$REF ;; esac
fi

mkdir -p "$OUT"
INC="-isystem $ROOT/Externals/libretro-common/include"
INC="$INC -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -DHAVE_EGL -o "$OUT/stutter-gl" \
   "$HERE/stutter.c" "$HERE/allocs.c" -ldl -lpthread -lEGL
"$OUT/gxgen" "$OUT/corpus.dff" 2 > /dev/null

# run <core> <name> <GL version, or none> <options>: its pictures in <dir>/pictures.txt
run() {
   core=$1
   rdir="$OUT/gl-$2"
   version=$3
   shift 3
   rm -rf "$rdir"
   mkdir -p "$rdir/system/parallel-gx1" "$rdir/save"
   # a link: every run keeps its directory
   ln -s "$ROOT/Data/Sys" "$rdir/system/parallel-gx1/Sys"
   if [ -n "$THREADS" ]; then
      export STUTTER_GL_THREADS="$THREADS"
   else
      unset STUTTER_GL_THREADS
   fi
   STUTTER_GL_VERSION=$version STUTTER_GL_WITHOUT=$WITHOUT STUTTER_FULL=$FULL "$OUT/stutter-gl" \
      "$core" "$OUT/$STREAM.dff" --backend gl \
      --frames "$FRAMES" --check --system "$rdir/system" --save "$rdir/save" \
      --opt dolphin_main_cpu_thread=disabled "$@" > "$rdir/run.txt" 2> "$rdir/log.txt" || true
   grep '^picture ' "$rdir/run.txt" | sed 's/^picture frame=[0-9]* //' > "$rdir/pictures.txt"
}

# a GL version, highest or es, and the core options of each run
O="--opt dolphin_"
STREAM=corpus
WITHOUT=
THREADS=
FULL=
status=0
n=0
while read -r version options; do
   n=$((n + 1))
   [ "$version" = highest ] && version=
   run "$CORE" "$n" "$version" $options
   dir="$OUT/gl-$n"
   pictures=$(wc -l < "$dir/pictures.txt")
   errors=$(sed -n 's/^gl errors=//p' "$dir/run.txt")
   what="${version:-highest} $options"
   if [ "$pictures" -eq 0 ]; then
      echo "glpictures $what: FAIL (no pictures; see $dir)"
      status=1
   elif [ "$errors" != 0 ]; then
      echo "glpictures $what: FAIL (GL errors: ${errors:-not counted}; see $dir)"
      status=1
   elif [ -z "$REF" ]; then
      echo "glpictures $what: PASS ($pictures pictures)"
   else
      run "$REF" "$n-ref" "$version" $options
      if cmp -s "$dir/pictures.txt" "$OUT/gl-$n-ref/pictures.txt"; then
         echo "glpictures $what: PASS ($pictures pictures, the reference's)"
      else
         echo "glpictures $what: FAIL (not the reference's pictures; see $dir)"
         status=1
      fi
   fi
done <<EOF
highest
3.3
highest ${O}anti_aliasing=2 ${O}efb_scale=2
3.3 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
highest ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
highest ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
es
es ${O}gpu_texture_decoding=enabled
es ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}anti_aliasing=2
EOF

# The resolution changed while the game runs: another option changing with it
# (one the pictures do not show) must not set it back
T="--turn dolphin_"
turned="${O}efb_scale=1 ${T}efb_scale=2"
run "$CORE" native "" ${O}efb_scale=1
run "$CORE" scale "" $turned
run "$CORE" scale-and-more "" $turned \
   ${O}defer_efb_copies=enabled ${T}defer_efb_copies=disabled
if cmp -s "$OUT/gl-native/pictures.txt" "$OUT/gl-scale/pictures.txt"; then
   echo "glpictures: FAIL (the resolution did not change; see $OUT/gl-scale)"
   status=1
elif cmp -s "$OUT/gl-scale/pictures.txt" "$OUT/gl-scale-and-more/pictures.txt"; then
   echo "glpictures resolution changed with another option: PASS"
else
   echo "glpictures: FAIL (another option set the resolution back; see $OUT/gl-scale-and-more)"
   status=1
fi

# No memory for one in so many of what is made from the 20th run to the 40th, or
# enough of it all along (0), with buffers mapped for good and mapped each time, and with
# programs linked before they are drawn with and on the driver's threads, where
# draws are left out until theirs is: what fails is tried again later, and the
# pictures are then the ones there would have been
FRAMES=130
"$OUT/gxgen" "$OUT/textures.dff" 1 textures 4 > /dev/null
# its first frame so often that the others are new while there is no memory
"$OUT/gxgen" --hold 22 "$OUT/random.dff" 1 random 7 > /dev/null
"$OUT/gxgen" "$OUT/copies.dff" 1 copies 3 > /dev/null
while read -r version WITHOUT threads fulls STREAM options; do
   what="$version without $WITHOUT, threads $threads, $STREAM${options:+ $options}"
   [ "$version" = highest ] && version=
   options="${O}shader_compilation_mode=0 $options"
   run "$CORE" memory "$version" $(echo "$options" | sed 's/ --opt [a-z_]*mode=3//')
   sort -u "$OUT/gl-memory/pictures.txt" > "$OUT/gl-plain.txt"
   [ "$threads" = none ] || THREADS=$threads
   for FULL in $(echo "$fulls" | tr , ' '); do
      run "$CORE" "full$FULL" "$version" $options
      dir="$OUT/gl-full$FULL"
      sed -n 's/^picture frame=\([0-9]*\) /\1 /p' "$dir/run.txt" \
         | awk '$1 >= 110 { print $2, $3, $4 }' | sort -u > "$dir/late.txt"
      if [ ! -s "$dir/late.txt" ] \
         || { [ "$FULL" != 0 ] && ! grep -q "^memory refused=[1-9]" "$dir/run.txt"; } \
         || ! grep -q "^gl errors=0" "$dir/run.txt" || grep -q "^gl errors=[1-9]" "$dir/run.txt" \
         || [ -n "$(comm -13 "$OUT/gl-plain.txt" "$dir/late.txt")" ]; then
         echo "glpictures $what, no memory for one in $FULL: FAIL (see $dir)"
         status=1
      else
         echo "glpictures $what, no memory for one in $FULL: PASS"
      fi
   done
   THREADS=
   FULL=
done <<EOF
highest nothing none 1,4 textures ${O}efb_scale=1 ${T}efb_scale=2
highest nothing none 1,4 textures --reset 7
es GL_EXT_buffer_storage none 1,4 random ${O}efb_scale=1 ${T}efb_scale=2
es GL_EXT_buffer_storage none 1,4 random --reset 7
es GL_EXT_buffer_storage 0 0,1 copies ${O}shader_compilation_mode=3
highest nothing 3 0,1 copies ${O}shader_compilation_mode=3
highest nothing 0 0,1,2 random ${O}shader_compilation_mode=1
EOF

# Where draws are left out until their shaders are there, they are there soon,
# also in a scene that comes after one that has asked for many, and where they
# are gone for a second and come back: no more
# pictures than this lack something
WITHOUT=
"$OUT/gxgen" "$OUT/cut.dff" 1 cut 2 > /dev/null
"$OUT/gxgen" "$OUT/burst.dff" 1 random 7 > /dev/null
"$OUT/gxgen" --hold 60 "$OUT/gap.dff" 1 random 7 > /dev/null
while read -r STREAM FRAMES most; do
   THREADS=
   run "$CORE" memory "" ${O}shader_compilation_mode=0
   sort -u "$OUT/gl-memory/pictures.txt" > "$OUT/gl-plain.txt"
   THREADS=0
   run "$CORE" soon "" ${O}shader_compilation_mode=3
   pictures=$(wc -l < "$OUT/gl-soon/pictures.txt")
   lacking=$(grep -cvxFf "$OUT/gl-plain.txt" "$OUT/gl-soon/pictures.txt" || true)
   if [ "$pictures" -lt $((FRAMES - 10)) ] || [ "$lacking" -gt "$most" ]; then
      echo "glpictures draws left out, $STREAM: FAIL (in $lacking of $pictures pictures; see" \
         "$OUT/gl-soon)"
      status=1
   else
      echo "glpictures draws left out, $STREAM: PASS (in $lacking of $pictures pictures)"
   fi
done <<EOF
copies 60 12
cut 130 57
burst 200 125
gap 250 41
EOF

# Where ubershaders draw until a draw's own shader is there, none is waited for
# while the driver links it. What is drawn is the same with the copies; of the
# random draws shaders.sh tells how near it is.
FRAMES=25
for STREAM in random copies; do
   THREADS=
   run "$CORE" memory "" ${O}shader_compilation_mode=0
   sort -u "$OUT/gl-memory/pictures.txt" > "$OUT/gl-plain.txt"
   THREADS=2
   run "$CORE" uber "" ${O}shader_compilation_mode=2
   dir="$OUT/gl-uber"
   waits=$(sed -n 's/^programs waited for=//p' "$dir/run.txt")
   if [ "$waits" != 0 ] || [ ! -s "$dir/pictures.txt" ] || { [ $STREAM = copies ] \
      && grep -qvxFf "$OUT/gl-plain.txt" "$dir/pictures.txt"; }; then
      echo "glpictures ubershaders, $STREAM: FAIL (${waits:-?} programs waited for; see $dir)"
      status=1
   else
      echo "glpictures ubershaders, $STREAM: PASS"
   fi
done
exit $status
