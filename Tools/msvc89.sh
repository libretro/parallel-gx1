#!/bin/sh
# Has clang read the Windows build's own sources as MSVC does, as C89: no
# GNU C, _MSC_VER set and MSVC's side of every #if. It must print PASS.
#
#   Tools/msvc89.sh [file ...]
#
# Needs clang and MinGW-w64: the makefile's flags for a Windows build come
# from CC (x86_64-w64-mingw32-gcc), the headers from MINGW_INCLUDE. Nothing
# is built. OUT keeps the log.

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
CC=${CC:-x86_64-w64-mingw32-gcc}
CLANG=${CLANG:-clang}
MINGW_INCLUDE=${MINGW_INCLUDE:-/usr/share/mingw-w64/include}
OUT=${OUT:-$ROOT/msvc89-out}

fail() { echo "FAIL: $1"; exit 1; }

[ -f "$MINGW_INCLUDE/_mingw.h" ] || fail "no MinGW-w64 headers at $MINGW_INCLUDE"
command -v "$CLANG" > /dev/null || fail "no $CLANG"
mkdir -p "$OUT/shim" || fail "no $OUT"
: > "$OUT/log"

# MinGW's headers define __attribute__ away for MSVC, which clang's need, and
# leave what they put in its place where MSVC takes none. Libraries say
# Windows.h, which Windows alone finds.
cat > "$OUT/shim/_mingw.h" << 'H'
#include_next <_mingw.h>
#undef __attribute__
#undef __MINGW_ATTRIB_NORETURN
#define __MINGW_ATTRIB_NORETURN
#undef __MINGW_ATTRIB_DEPRECATED
#define __MINGW_ATTRIB_DEPRECATED
H
echo '#include <windows.h>' > "$OUT/shim/Windows.h"

RES=$("$CLANG" -print-resource-dir)
# inline is for mGBA's headers: MSVC before 2015 has __inline alone. The
# intrinsics are there on MSVC whatever it builds for.
FLAGS="--target=x86_64-pc-windows-msvc18.0 -std=c89 -fms-compatibility -fms-extensions
 -nostdinc -isystem $OUT/shim -isystem $RES/include -isystem $MINGW_INCLUDE
 -U__clang__ -Dinline=__inline -msse4.2 -mavx2 -mfma -Wno-everything -Wimplicit-function-declaration
 -Wdeclaration-after-statement -Wvla -Wincompatible-pointer-types -Wint-conversion -Wgnu
 -ferror-limit=0 -fsyntax-only"

cd "$ROOT" || fail "no $ROOT"
make -n -B platform=win CC="$CC" 2> /dev/null | grep -- ' -c [./]*Source/' > "$OUT/commands"
[ -s "$OUT/commands" ] || fail "the makefile names no sources"

n=0
while IFS= read -r line; do
   file=$(printf '%s\n' "$line" | sed 's/.* -c \([^ ]*\).*/\1/; s/^\.\///')
   if [ $# -gt 0 ]; then
      case " $* " in *" $file "*) ;; *) continue ;; esac
   fi
   # the include paths and definitions alone
   defs=$(printf '%s\n' "$line" | sed 's/-isystem /-isystem/g' | tr ' ' '\n' \
      | grep -E '^-(I|D|isystem)' | tr '\n' ' ')
   # shellcheck disable=SC2086
   eval "\"$CLANG\" $(echo $FLAGS) $defs \"$file\"" >> "$OUT/log" 2>&1
   # clang takes GNU C's names wherever they are: what the core's own lines
   # still have of them once MSVC's side of each #if is taken, past what its
   # headers make of offsetof, va_start, isnan and the intrinsics.
   # shellcheck disable=SC2086
   eval "\"$CLANG\" $(echo $FLAGS) -Wno-everything -E $defs \"$file\"" 2> /dev/null | awk '
      /^# [0-9]+ "/ { line = $2; split($0, q, "\""); name = q[2]; core = name ~ /Source\/Core/; next }
      core {
         text = $0
         gsub(/"([^"\\]|\\.)*"/, "", text)
         gsub(/__builtin_(offsetof|va_[a-z]+|choose_expr|ia32_[a-z0-9_]+|shufflevector|convertvector|types_compatible_p|trap)/, "", text)
         if (match(text, /__(builtin_[a-z0-9_]+|attribute__|asm__|thread|extension__)/))
            print name ":" line ": error: GNU " substr(text, RSTART, RLENGTH)
      }
      { line++ }' >> "$OUT/log"
   n=$((n + 1))
done < "$OUT/commands"
[ $n -gt 0 ] || fail "none of the files is built for Windows"

# Where MinGW's headers and clang's have it their own way, not the core
grep -E '(error|warning): ' "$OUT/log" \
   | grep -vE "'_setjmp'|'_stat64'|function 'CM_(Unr|R)egister_Notification'" \
   | grep -vE "'CM_Get_Device_Interface_PropertyW'|/mGBA/|generated\.$" | sort -u > "$OUT/found"
if [ -s "$OUT/found" ]; then
   head -40 "$OUT/found"
   fail "$(wc -l < "$OUT/found") in $n files"
fi
echo "PASS: $n files"
