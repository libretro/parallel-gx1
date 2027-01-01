#!/bin/sh
# The emulated USB devices on their own: the Wii Speak, the Logitech microphone,
# the Skylanders portal and the Infinity base. usbdev.c sends them transfers as
# titles do, and looks at whether they go on from a savestate as they did after
# it was made, and at what the microphones have when frames are run ahead.
# usbpass.c does the same with a device that is passed through, and btpass.c with
# a Bluetooth adapter.
#
#    Tools/stutter/usbdev.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/IOS/USB/Emulated, to UsbScan.c, to LibusbDevice.c or to Bluetooth
# passthrough. No core is needed.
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
   *mingw*) EXE=.exe; LIBS="-lws2_32 -static" ;;
   *) EXE=; LIBS="-lpthread -lm" ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
CORE=$ROOT/Source/Core
RETRO=$ROOT/Externals/libretro-common
USB=$CORE/Core/IOS/USB
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS \
   -DHAVE_THREAD_STORAGE -I"$CORE" -isystem "$RETRO/include" \
   -o "$OUT/usbdev$EXE" "$HERE/usbdev.c" "$USB"/Emulated/*.c \
   "$USB"/Emulated/Skylanders/*.c "$USB/UsbDevice.c" "$USB/UsbScan.c" "$USB/UsbTransfer.c" \
   "$CORE/Common/CallGate.c" "$CORE/Common/FrameClock.c" "$CORE/Common/PointerWrap.c" \
   "$CORE/Common/ParallelFor.c" "$CORE/Common/Quiesce.c" "$CORE/Common/RFile.c" \
   "$CORE/Common/Thread.c" \
   "$RETRO/crypto/crypto.c" "$RETRO/hash/lrc_hash.c" "$RETRO/streams/file_stream.c" \
   "$RETRO/vfs/vfs_implementation.c" "$RETRO/file/file_path.c" \
   "$RETRO/file/file_path_io.c" "$RETRO/utils/md5.c" "$RETRO/string/rstrtod.c" \
   "$RETRO/encodings/encoding_utf.c" "$RETRO/compat/fopen_utf8.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/time/rtime.c" "$RETRO/string/stdstring.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/queues/retro_spsc.c" "$RETRO/features/features_cpu.c" $LIBS

# One that is passed through, on a libusb of the harness's own
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS -DHAVE_THREAD_STORAGE -D__LIBUSB__ \
   -I"$CORE" -I"$ROOT/Externals/libusb/libusb/libusb" -isystem "$RETRO/include" \
   -o "$OUT/usbpass$EXE" "$HERE/usbpass.c" "$USB/LibusbDevice.c" "$USB/UsbDevice.c" \
   "$USB/UsbTransfer.c" "$CORE/Common/CallGate.c" "$CORE/Common/ParallelFor.c" \
   "$CORE/Common/PointerWrap.c" "$CORE/Common/Thread.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/features/features_cpu.c" "$RETRO/compat/compat_strl.c" \
   "$RETRO/time/rtime.c" $LIBS

# The Bluetooth module with an adapter of the host, on another
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS -DHAVE_THREAD_STORAGE -D__LIBUSB__ \
   -I"$CORE" -I"$ROOT/Externals/libusb/libusb/libusb" -isystem "$RETRO/include" \
   -o "$OUT/btpass$EXE" "$HERE/btpass.c" "$USB/Bluetooth/BluetoothReal.c" \
   "$USB/Bluetooth/BluetoothAdapter.c" "$USB/UsbTransfer.c" "$CORE/Core/IOS/IosRequest.c" \
   "$CORE/Common/CallGate.c" "$CORE/Common/CommonFuncs.c" "$CORE/Common/Network.c" \
   "$CORE/Common/ParallelFor.c" "$CORE/Common/PointerWrap.c" "$CORE/Common/StringUtil.c" \
   "$CORE/Common/Thread.c" "$CORE/Common/ValueText.c" \
   "$RETRO/encodings/encoding_shiftjis.c" "$RETRO/encodings/encoding_utf.c" \
   "$RETRO/queues/retro_spsc.c" "$RETRO/rthreads/rthreads.c" \
   "$RETRO/rthreads/retro_eventcount.c" "$RETRO/features/features_cpu.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/time/rtime.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/usbdev$EXE" "$seed" || { echo "FAIL seed $seed"; status=1; }
   $RUN "$OUT/usbpass$EXE" "$seed" || { echo "FAIL seed $seed, passed through"; status=1; }
   $RUN "$OUT/btpass$EXE" "$seed" || { echo "FAIL seed $seed, Bluetooth"; status=1; }
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "usbdev: PASS"
exit $status
