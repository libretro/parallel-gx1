#!/bin/sh
# The write gather pipe: gatherpipe.c writes to it at random, next to a plain
# one, and looks at the memory after each step.
#
#    Tools/stutter/gatherpipe.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/HW/GPFifo.c. No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-5}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS=-lpthread ;;
esac
case "$(uname -m)" in
   arm64|aarch64) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -I"$ROOT/Source/Core" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/gatherpipe$EXE" \
   "$HERE/gatherpipe.c" "$ROOT/Source/Core/Core/HW/GPFifo.c" \
   "$ROOT/Source/Core/Common/PointerWrap.c" "$ROOT/Source/Core/Common/ParallelFor.c" \
   "$ROOT/Externals/libretro-common/features/features_cpu.c" \
   "$ROOT/Externals/libretro-common/time/rtime.c" \
   "$ROOT/Externals/libretro-common/rthreads/rthreads.c" \
   "$ROOT/Externals/libretro-common/rthreads/retro_eventcount.c" \
   "$ROOT/Externals/libretro-common/compat/compat_strl.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/gatherpipe$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "gatherpipe: PASS"
exit $status
