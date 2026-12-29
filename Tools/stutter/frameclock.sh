#!/bin/sh
# The frame clock: frameclock.c has threads wait for its frames, and checks
# that each is woken for the one it waits for, and for no others.
#
#    Tools/stutter/frameclock.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Common/FrameClock.c, and also with
#
#    CFLAGS="-fsanitize=thread"
#
# No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
RETRO=$ROOT/Externals/libretro-common
SEEDS=${1:-5}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS=-lpthread ;;
esac
$CC -std=gnu89 -Wall -O2 -g $CFLAGS -I"$ROOT/Source/Core" -isystem "$RETRO/include" \
   -o "$OUT/frameclock$EXE" "$HERE/frameclock.c" "$ROOT/Source/Core/Common/FrameClock.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/frameclock$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "frameclock: PASS"
exit $status
