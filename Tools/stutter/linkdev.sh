#!/bin/sh
# The links to other emulators: linkdev.c is a game with a GBA emulator at a
# controller port and with the Triforce board's sockets, and what is at their
# other end, with frames that are run ahead and taken back.
#
#    Tools/stutter/linkdev.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# SI_DeviceGBA.c or to AMMediaboard.c's network. No core is needed. The seeds
# that are even load savestates, and the others do not. It uses the ports the
# GBA emulators do, so nothing else can meanwhile.
# CFLAGS="-fsanitize=address,undefined" and the like work, CC builds for
# another machine and RUN runs it there.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-20}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   *mingw*) EXE=.exe; LIBS="-lws2_32 -liphlpapi -static" ;;
   *) EXE=; LIBS="-lpthread -lm" ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
CORE=$ROOT/Source/Core
RETRO=$ROOT/Externals/libretro-common
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS \
   -DHAVE_THREAD_STORAGE -I"$CORE" -isystem "$RETRO/include" \
   -o "$OUT/linkdev$EXE" "$HERE/linkdev.c" "$CORE/Core/HW/DVD/AMMediaboard.c" \
   "$CORE/Core/HW/SI/SI_DeviceGBA.c" "$CORE/Common/CommonFuncs.c" \
   "$CORE/Common/FrameClock.c" "$CORE/Common/NetSocket.c" "$CORE/Common/Network.c" \
   "$CORE/Common/ParallelFor.c" "$CORE/Common/PointerWrap.c" "$CORE/Common/Quiesce.c" \
   "$CORE/Common/SocketContext.c" "$CORE/Common/StringUtil.c" "$CORE/Common/Thread.c" \
   "$CORE/Common/ValueText.c" "$RETRO/compat/compat_strl.c" \
   "$RETRO/encodings/encoding_shiftjis.c" "$RETRO/encodings/encoding_utf.c" \
   "$RETRO/features/features_cpu.c" "$RETRO/net/net_compat.c" "$RETRO/net/net_socket.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/string/stdstring.c" "$RETRO/time/rtime.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/linkdev$EXE" "$seed" || { echo "FAIL seed $seed"; status=1; }
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "linkdev: PASS"
exit $status
