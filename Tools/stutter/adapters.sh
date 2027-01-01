#!/bin/sh
# The adapters that have a network or another program at their other end,
# with one there: netpeer.c is it, and exidev.c the program on the core.
#
#    Tools/stutter/adapters.sh <core>
#
# What is sent comes back whole through the broadband adapter on a tapserver
# and on XLink Kai, the modem and the USB Gecko. A server that does not
# read, does not answer or is not there holds up nothing, and a frame that is
# lost leaves the next as it was. All of it holds as well with frames that are
# run ahead and taken back, and a state in another session has its network.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. RUN is put before the core's program, for one that is
# built with a sanitizer. It takes ports 23451 to 23455 and those of the
# adapters. By hand, for any change to them; races.sh runs it too.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS=; NET=-lws2_32 ;;
   *) EXE=; LIBS="-ldl"; NET= ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/exidev$EXE" "$HERE/exidev.c" $LIBS
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/netpeer$EXE" \
   "$HERE/netpeer.c" $NET

DIR=$OUT/adapters-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/exidev$EXE" "$DIR/exi.dol"

status=0
fail() {
   echo "adapters: FAIL ($*)"
   status=1
}

# with <name> <the peer and its arguments>: starts it; done_with stops it
with() {
   name=$1
   shift
   "$OUT/netpeer$EXE" "$@" > "$DIR/$name.peer" 2>&1 &
   peer=$!
   case "$1" in gecko) return ;; esac
   n=0
   until grep -q ready "$DIR/$name.peer" || [ $n -ge 20 ]; do
      sleep 1
      n=$((n + 1))
   done
}
done_with() {
   # what it says last comes as the core lets go of it
   sleep 1
   kill $peer 2> /dev/null || true
   wait $peer 2> /dev/null || true
   tr -d '\r' < "$DIR/$name.peer" > "$DIR/$name.said"
}
said() { grep -c "^$1\$" "$DIR/$name.said" || true; }

settings() {
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   { echo "[Core]"; printf '%s\n' "$@"; } > "$DIR/save/User/Config/Dolphin.ini"
}

# play <A> <SP1> <mode> [seed] [rounds]: what is given it from $DIR/in, for
# a minute at the most (ten with RUN)
play() {
   a=$1
   sp1=$2
   shift 2
   limit=60
   [ -z "$RUN" ] || limit=600
   if ! (cd "$DIR" && timeout $limit $RUN "$OUT/exidev$EXE" "$CORE" exi.dol "$DIR/system" \
         "$DIR/save" "$a" 255 "$sp1" "$@") < "$DIR/in" 2> "$DIR/$name.log" > "$DIR/$name.txt"; then
      fail "$name stopped; see $DIR/$name.txt and .log"
   fi
}

MAC=0009bf000001
frames=40
n=0
while [ $n -lt $frames ]; do
   echo "send 0009bf000002${MAC}88b5$(printf "%0$((92 + n * 74))d" $n)"
   echo "await $((n - 1))"
   n=$((n + 1))
done > "$DIR/echo.in"
echo "await $frames" >> "$DIR/echo.in"
sed -n "s/^send 0009bf000002$MAC/got ${MAC}0009bf000002/p" "$DIR/echo.in" > "$DIR/echo.want"
came_back() {
   grep '^got' "$DIR/$name.txt" | tr -d '\r' | cmp -s - "$DIR/echo.want" ||
      fail "$name: not the frames that were sent; see $DIR/$name.txt"
}

cp "$DIR/echo.in" "$DIR/in"
with tapserver tap 23451
settings "BBA_TAPSERVER_DESTINATION = 127.0.0.1:23451"
play 255 11 net
done_with
came_back
[ "$(said "frames $frames")" = 1 ] || fail "tapserver: the connection is not let go of"

# A state is on the network in a session that has not been, without a reset
echo "save $DIR/state" > "$DIR/in"
with tapserver-keep tap 23451
settings "BBA_TAPSERVER_DESTINATION = 127.0.0.1:23451"
play 255 11 net
done_with
cp "$DIR/echo.in" "$DIR/in"
with tapserver-resume tap 23451
settings "BBA_TAPSERVER_DESTINATION = 127.0.0.1:23451"
play 255 11 net-resume "$DIR/state"
done_with
came_back

# the client's answer has to be there first
{ echo "pause 1000"; cat "$DIR/echo.in"; } > "$DIR/in"
with xlink xlink
settings "BBA_XLINK_IP = 127.0.0.1"
play 255 10 net
done_with
came_back
[ "$(said "disconnect $frames")" = 1 ] || fail "xlink: the client is not told of the end"

# A frame before the client has answered is lost, and is no part of the next
frame="0009bf000002${MAC}88b5$(printf %092d 1)"
with xlink-late xlink late
settings "BBA_XLINK_IP = 127.0.0.1"
{ echo "send $frame"; echo "pause 4000"; echo "send $frame"; echo "await 1"; } > "$DIR/in"
play 255 10 net
done_with
if [ "$(said "frame 60")" != 1 ] || [ "$(grep -c '^frame' "$DIR/$name.said")" != 1 ]; then
   fail "xlink-late: a frame of another size; see $DIR/$name.said"
fi

# More than any socket holds, to one that never reads
n=0
while [ $n -lt 5000 ]; do
   echo "send 0009bf000002${MAC}88b5$(printf %02800d $n)"
   n=$((n + 1))
done > "$DIR/in"
port=23452
for what in stall busy; do
   with tapserver-$what $what $port
   settings "BBA_TAPSERVER_DESTINATION = 127.0.0.1:$port"
   play 255 11 net
   done_with
   port=23453
done
# ... and to none at all
name=tapserver-none
settings "BBA_TAPSERVER_DESTINATION = 127.0.0.1:23455"
play 255 11 net

: > "$DIR/in"
with modem modem 23454
settings "MODEM_TAPSERVER_DESTINATION = 127.0.0.1:23454"
play 255 13 modem 1 4000
done_with
[ "$(said "same 30")" = 2 ] || fail "modem: not the frames that were sent; see $DIR/$name.said"
[ "$(grep -c CONNECT "$DIR/$name.txt")" = 2 ] || fail "modem: it does not connect twice"
: > "$DIR/in"
with modem-keep modem 23454
settings "MODEM_TAPSERVER_DESTINATION = 127.0.0.1:23454"
play 255 13 modem-keep "$DIR/state"
done_with
with modem-resume modem 23454
settings "MODEM_TAPSERVER_DESTINATION = 127.0.0.1:23454"
play 255 13 modem-resume "$DIR/state" 4000
done_with
[ "$(said "same 30")" = 2 ] || fail "modem-resume: no line; see $DIR/$name.said"
name=modem-none
settings "MODEM_TAPSERVER_DESTINATION = 127.0.0.1:23455"
play 255 13 modem 1 4
grep -q "NO ANSWER" "$DIR/$name.txt" || fail "modem: an answer from nothing"

with gecko gecko
settings "SlotA = 7"
play 7 255 echo 1 4000
done_with
[ "$(said "same 1")" = 3 ] || fail "gecko: not the bytes that were sent; see $DIR/$name.said"

if [ -z "$RUN_AHEAD" ]; then
   RUN_AHEAD=2 sh "$HERE/adapters.sh" "$CORE" > "$OUT/adapters-ahead.txt" 2>&1 ||
      { sed 's/FAIL/FAIL run ahead/' "$OUT/adapters-ahead.txt"; status=1; }
fi

[ $status -eq 0 ] && echo "adapters: PASS"
exit $status
