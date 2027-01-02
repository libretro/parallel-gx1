#!/bin/sh
# Titles installed to the Wii's NAND: esimport.c installs a title and then
# another version of it, which stops at every step there is on the way, or has
# no room. After that the title is one of the two, whole, and its save is there.
#
#    Tools/stutter/esimport.sh
#
# Exits 0 and prints PASS when it is. By hand, for any change to the imports in
# Core/IOS/ES/EsCore.c or to Core/IOS/FS/NandFs.c, and also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#
# No core is needed. CC builds for another machine and RUN runs it there, as in
# fpurc.sh; the steps, and what a power loss would leave, are for Linux alone
# (powerloss.c).

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   *mingw*)
      EXE=.exe
      LIBS=-lbcrypt
      # What the files call and nothing here does, which is left out elsewhere
      for name in MD5_Init MD5_Update MD5_Final disc_region_of_sys_menu sjis_to_utf8 parallel_for \
         held_state_current_index mem_copy_from_emu mem_copy_string_from_emu mem_copy_to_emu \
         mem_memset mem_read_u32 mem_write_u8 mem_write_u16 mem_write_u32; do
         LIBS="$LIBS -Wl,--defsym,$name=main"
      done
      ;;
   *) EXE=; LIBS="-DHAVE_MMAP -lpthread -lm" ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64 -march=armv8-a+crc" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
RETRO="$ROOT/Externals/libretro-common"
# The sections, as there is more in the files than what is needed here
$CC -std=gnu89 -Wall -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -D_FILE_OFFSET_BITS=64 \
   -D_DEFAULT_SOURCE -ffunction-sections -fdata-sections -Wl,--gc-sections $CFLAGS -I"$SRC" \
   -isystem "$RETRO/include" -o "$OUT/esimport$EXE" "$HERE/esimport.c" \
   "$SRC/Core/HeldLog.c" "$SRC/Core/IOS/FS/NandFs.c" "$SRC/Core/IOS/FS/FsCore.c" \
   "$SRC/Core/IOS/ES/EsCore.c" "$SRC/Core/IOS/ES/EsFormats.c" "$SRC/Core/IOS/IOSC.c" \
   "$SRC/Core/WiiNand.c" "$SRC/Core/SysConf.c" "$RETRO/crypto/crypto.c" "$RETRO/crypto/pk.c" \
   "$RETRO/crypto/kdf.c" \
   "$SRC/Common/CommonFuncs.c" "$SRC/Common/FileUtil.c" "$SRC/Common/FrameClock.c" \
   "$SRC/Common/LastingFiles.c" "$SRC/Common/NandPaths.c" "$SRC/Common/Thread.c" \
   "$SRC/Common/PointerWrap.c" "$SRC/Common/RFile.c" "$SRC/Common/StringUtil.c" \
   "$SRC/Common/ValueText.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/compat/compat_strcasestr.c" \
   "$RETRO/compat/fopen_utf8.c" "$RETRO/encodings/encoding_utf.c" \
   "$RETRO/features/features_cpu.c" "$RETRO/file/file_path.c" "$RETRO/file/file_path_io.c" \
   "$RETRO/file/retro_dirent.c" "$RETRO/hash/lrc_hash.c" "$RETRO/string/rstrtod.c" \
   "$RETRO/string/stdstring.c" "$RETRO/streams/file_stream.c" "$RETRO/time/rtime.c" \
   "$RETRO/vfs/vfs_implementation.c" "$RETRO/rthreads/rthreads.c" \
   "$RETRO/rthreads/retro_eventcount.c" $LIBS

DIR=$OUT/esimport.d
status=0
it() { # <folder> <step>...
   folder=$DIR/$1
   shift
   if ! $RUN "$OUT/esimport$EXE" "$folder" "$@"; then
      echo "esimport: FAIL ($folder $*)"
      status=1
   fi
}

rm -rf "$DIR"
mkdir -p "$DIR"
it a first
it a check 1
cp -r "$DIR/a" "$DIR/first"
it a second
it a check 2
it a check 2

if [ "$(uname -s)$RUN" = Linux ]; then
   for room in 3000 21500 22020; do
      rm -rf "$DIR/b"
      cp -r "$DIR/first" "$DIR/b"
      it b second $room
      it b check 1
      it b second
      it b check 2
   done
fi

if [ "$(uname -s)$RUN$CFLAGS" = Linux ]; then
   $CC -std=c89 -pedantic -Wall -Wextra -O2 -shared -fPIC -o "$OUT/powerloss.so" \
      "$HERE/powerloss.c" -ldl
   # stops <folder to start from> <version after>
   stops() {
      step=1
      while :; do
         rm -rf "$DIR/c"
         [ -z "$1" ] || cp -r "$DIR/$1" "$DIR/c"
         code=0
         POWERLOSS_STOPS=$step LD_PRELOAD=$OUT/powerloss.so "$OUT/esimport" "$DIR/c" second ||
            code=$?
         [ $code = 99 ] || break
         # and then the next start
         code=0
         POWERLOSS_STOPS=$((step % 5 + 1)) LD_PRELOAD=$OUT/powerloss.so \
            "$OUT/esimport" "$DIR/c" check 9 > /dev/null || code=$?
         it c check "$2"
         [ $status = 0 ] || break
         step=$((step + 1))
      done
      echo "$step steps"
   }
   stops first 3
   stops "" 4
   [ $step -gt 10 ] || status=1

   # the disk has all of it before the title is replaced
   cp -r "$DIR/first" "$DIR/d"
   mkdir "$DIR/left"
   POWERLOSS=$DIR/left LD_PRELOAD=$OUT/powerloss.so "$OUT/esimport" "$DIR/d" second || status=1
   for file in "$DIR"/d/nand/title/*/*/content/* "$DIR/d/nand/shared1/00000001.app"; do
      cmp "$file" "$DIR/left/$(basename "$file")" || status=1
   done
fi

[ $status -ne 0 ] || echo "esimport: PASS"
exit $status
