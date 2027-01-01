#!/bin/sh
# The threads shaders compile on and their queue (shaderqueue.c): no core is
# needed.
#
#    Tools/stutter/shaderqueue.sh
#
# Prints PASS for each thing it looks at, or what failed, and exits 1. OUT is
# where it builds, and SANITIZE (thread) what it is built with besides. By
# hand, for any change to Source/Core/VideoCommon/AsyncShaderCompiler.c.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
COMMON=$ROOT/Externals/libretro-common
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS="$COMMON/time/rtime.c" ;;
   *) EXE=; LIBS=-lpthread ;;
esac
$CC -std=gnu89 -Wall -Wextra -O2 -g ${SANITIZE:+-fsanitize=$SANITIZE} -DHAVE_THREADS \
   -isystem "$COMMON/include" -I"$ROOT/Source/Core" -o "$OUT/shaderqueue$EXE" \
   "$HERE/shaderqueue.c" "$COMMON/rthreads/rthreads.c" "$COMMON/rthreads/retro_eventcount.c" $LIBS

if ! timeout 60 "$OUT/shaderqueue$EXE"; then
   echo "shaderqueue: FAIL (or it waited for ever)"
   exit 1
fi
echo "shaderqueue: PASS"
