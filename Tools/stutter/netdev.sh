#!/bin/sh
# The Wii's network on its own: netdev.c is a title and a server, which send
# each other streams over sockets of this machine's, look names up and send
# mails, with frames that are run ahead and taken back, and with savestates
# in the same session and in another.
#
#    Tools/stutter/netdev.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/IOS/Network. No core is needed. The seeds that are even load
# savestates, and the others do not.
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
NET=$CORE/Core/IOS/Network
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS \
   -DHAVE_THREAD_STORAGE -I"$CORE" -isystem "$RETRO/include" \
   -o "$OUT/netdev$EXE" "$HERE/netdev.c" "$NET/IosSockets.c" "$NET/SslDevice.c" \
   "$NET/IP/IpTopDevice.c" "$NET/KD/KdDevice.c" "$CORE/Core/IOS/IosRequest.c" \
   "$CORE/Common/CommonFuncs.c" "$CORE/Common/FrameClock.c" "$CORE/Common/Network.c" \
   "$CORE/Common/ParallelFor.c" "$CORE/Common/PointerWrap.c" "$CORE/Common/Quiesce.c" \
   "$CORE/Common/SocketContext.c" "$CORE/Common/StringUtil.c" "$CORE/Common/Thread.c" \
   "$CORE/Common/ValueText.c" "$CORE/Common/WorkQueue.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/compat/fopen_utf8.c" "$RETRO/crypto/crypto.c" \
   "$RETRO/crypto/kdf.c" "$RETRO/encodings/encoding_shiftjis.c" \
   "$RETRO/encodings/encoding_utf.c" "$RETRO/features/features_cpu.c" \
   "$RETRO/file/file_path.c" "$RETRO/file/file_path_io.c" "$RETRO/hash/lrc_hash.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/streams/file_stream.c" "$RETRO/string/rstrtod.c" "$RETRO/string/stdstring.c" \
   "$RETRO/time/rtime.c" "$RETRO/utils/md5.c" "$RETRO/vfs/vfs_implementation.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/netdev$EXE" "$seed" || { echo "FAIL seed $seed"; status=1; }
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "netdev: PASS"
exit $status
