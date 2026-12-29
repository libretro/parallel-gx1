#!/bin/sh
# The write gather pipe: gatherpipe.c writes to it at random, next to a plain
# one, and looks at the memory after each step. quietblocks.c has it with the
# command processor and the FIFO, and checks the blocks these are not told of.
#
#    Tools/stutter/gatherpipe.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/HW/GPFifo.c, or to how VideoCommon/CommandProcessor.c and Fifo.c take
# its blocks. No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SRC=$ROOT/Source/Core
RETRO=$ROOT/Externals/libretro-common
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

# build <program> <more sources>
build() {
   NAME=$1
   shift
   $CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -I"$SRC" -isystem "$RETRO/include" \
      -o "$OUT/$NAME$EXE" "$HERE/$NAME.c" "$SRC/Core/HW/GPFifo.c" "$@" \
      "$SRC/Common/PointerWrap.c" "$SRC/Common/ParallelFor.c" \
      "$RETRO/features/features_cpu.c" "$RETRO/time/rtime.c" "$RETRO/rthreads/rthreads.c" \
      "$RETRO/rthreads/retro_eventcount.c" "$RETRO/compat/compat_strl.c" $LIBS
}

build gatherpipe
build quietblocks "$SRC/Core/HW/MMIO.c" "$SRC/VideoCommon/CommandProcessor.c" \
   "$SRC/VideoCommon/Fifo.c" "$SRC/VideoCommon/GpuLoop.c"

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/gatherpipe$EXE" "$seed" || status=1
   $RUN "$OUT/quietblocks$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "gatherpipe: PASS"
exit $status
