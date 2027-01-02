#!/bin/sh
# The Wii's NAND, its SD card and a file of the host's while a frontend runs
# ahead: nand.c changes files by chance and goes back to held states, where all has to be as it was.
#
#    Tools/stutter/nand.sh [rounds] [seed]
#
# On Linux also that what titles write is on the disk before long, for a power
# loss to leave it (powerloss.c).
#
# Exits 0 and prints PASS when it is. By hand, for any change to
# Core/IOS/FS/NandFs.c, Common/LastingFiles.c, Core/IOS/SDIO, Core/HeldLog.c or Core/HeldFile.c, and
# also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#
# No core is needed. CC builds for another machine and RUN runs it there, as in
# fpurc.sh.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ROUNDS=${1:-40}
SEED=${2:-1}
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
# The sections, as the kernel has more than what the card needs of it
$CC -std=gnu89 -Wall -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -D_FILE_OFFSET_BITS=64 \
   -D_DEFAULT_SOURCE -ffunction-sections -fdata-sections -Wl,--gc-sections $CFLAGS -I"$SRC" \
   -isystem "$RETRO/include" -o "$OUT/nand$EXE" "$HERE/nand.c" \
   "$SRC/Core/HeldLog.c" "$SRC/Core/HeldFile.c" \
   "$SRC/Core/IOS/FS/NandFs.c" "$SRC/Core/IOS/SDIO/SdioDevice.c" \
   "$SRC/Common/CommonFuncs.c" "$SRC/Common/FileUtil.c" "$SRC/Common/FrameClock.c" \
   "$SRC/Common/LastingFiles.c" "$SRC/Common/NandPaths.c" "$SRC/Common/Thread.c" \
   "$SRC/Common/PointerWrap.c" "$SRC/Common/RFile.c" "$SRC/Common/ValueText.c" \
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
   mkdir -p "$OUT/nand.d/left"
   POWERLOSS=$OUT/nand.d/left LD_PRELOAD=$OUT/powerloss.so \
      "$OUT/nand" "$OUT/nand.d" lasting "$OUT/nand.d/left"
}

rm -rf "$OUT/nand.d"
if $RUN "$OUT/nand$EXE" "$OUT/nand.d" "$ROUNDS" "$SEED" && lasting; then
   echo "nand: PASS"
else
   echo "nand: FAIL"
   exit 1
fi
