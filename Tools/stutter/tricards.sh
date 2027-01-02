#!/bin/sh
# The Triforce's magnetic and IC cards: tricards.c has the readers make, write
# and read them, also with a disk that is full, and on Linux with what a power
# loss would leave (powerloss.c).
#
#    Tools/stutter/tricards.sh
#
# Exits 0 and prints PASS when the cards and their files are as they are to be.
# By hand, for any change to Core/HW/MagCard, Core/HW/Triforce/ICCardReader.c
# or Core/HeldFile.c, and also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#
# No core is needed. CC builds for another machine and RUN runs it there, as in
# fpurc.sh.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   *mingw*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-DHAVE_MMAP -lpthread -lm" ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64 -march=armv8-a+crc" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
RETRO="$ROOT/Externals/libretro-common"
$CC -std=gnu89 -Wall -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -D_FILE_OFFSET_BITS=64 \
   -D_DEFAULT_SOURCE -ffunction-sections -fdata-sections -Wl,--gc-sections $CFLAGS -I"$SRC" \
   -isystem "$RETRO/include" -o "$OUT/tricards$EXE" "$HERE/tricards.c" \
   "$SRC"/Core/HW/MagCard/*.c "$SRC"/Core/HW/Triforce/*.c \
   "$SRC/Core/HeldFile.c" "$SRC/Core/HeldLog.c" "$SRC/Common/CommonFuncs.c" \
   "$SRC/Common/FileUtil.c" "$SRC/Common/FrameClock.c" "$SRC/Common/LastingFiles.c" \
   "$SRC/Common/PointerWrap.c" "$SRC/Common/RFile.c" "$SRC/Common/StringUtil.c" \
   "$SRC/Common/Thread.c" "$SRC/Common/ValueText.c" "$RETRO/encodings/encoding_shiftjis.c" \
   "$RETRO/formats/json/rjson.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/compat/compat_strcasestr.c" \
   "$RETRO/compat/fopen_utf8.c" "$RETRO/encodings/encoding_utf.c" \
   "$RETRO/features/features_cpu.c" "$RETRO/file/file_path.c" "$RETRO/file/file_path_io.c" \
   "$RETRO/file/retro_dirent.c" "$RETRO/hash/lrc_hash.c" "$RETRO/string/rstrtod.c" \
   "$RETRO/string/stdstring.c" "$RETRO/streams/file_stream.c" "$RETRO/time/rtime.c" \
   "$RETRO/vfs/vfs_implementation.c" "$RETRO/rthreads/rthreads.c" \
   "$RETRO/rthreads/retro_eventcount.c" $LIBS

lasting() {
   case "$(uname -s)$RUN$EXE$CFLAGS" in Linux) ;; *) return 0 ;; esac
   $CC -std=c89 -pedantic -Wall -Wextra -O2 -shared -fPIC -o "$OUT/powerloss.so" \
      "$HERE/powerloss.c" -ldl
   mkdir -p "$OUT/tricards.d/left"
   POWERLOSS=$OUT/tricards.d/left LD_PRELOAD=$OUT/powerloss.so \
      "$OUT/tricards" "$OUT/tricards.d" "$OUT/tricards.d/left"
}

rm -rf "$OUT/tricards.d"
if $RUN "$OUT/tricards$EXE" "$OUT/tricards.d" && lasting; then
   echo "tricards: PASS"
else
   echo "tricards: FAIL"
   exit 1
fi
