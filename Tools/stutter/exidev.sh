#!/bin/sh
# Everything that can be on the EXI channels, asked for things by a
# GameCube program: exidev.c writes it and runs it on the core.
#
#    Tools/stutter/exidev.sh <core> [reference core] [seeds]
#
# With a reference, random transfers with each device, and states made and
# loaded in between, have to read the same on both, and the states have to
# be the same. Without one, or besides, no transfer however odd stops the
# core, and the microphone's samples come whole and at their rate.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to the EXI channels or their
# devices; the odd transfers say more on a core built with sanitizers.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
SEEDS=${3:-4}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
ROUNDS=${ROUNDS:-300}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [reference core] [seeds]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
case "$REFERENCE" in /*|"") ;; *) REFERENCE=$PWD/$REFERENCE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/exidev$EXE" "$HERE/exidev.c" $LIBS

DIR=$OUT/exidev-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/exidev$EXE" "$DIR/exi.dol"

# a cartridge and its save, of a size given
head -c 65536 "$HERE/exidev.c" > "$DIR/rom"

status=0

# play <name> <core> <A> <B> <SP1> <save size> <mode> [seed] [rounds]: from
# a new save directory, what it prints in $DIR/<name>.txt
play() {
   home=$DIR/$1
   run=$1
   core=$2
   save=$6
   # the same paths for both cores
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   cp "$DIR/rom" "$DIR/save/cart.gba"
   [ "$save" = 0 ] || head -c "$save" "$HERE/memcard.c" > "$DIR/save/cart.sav"
   cat > "$DIR/save/User/Config/Dolphin.ini" << END
[Core]
SlotA = $3
SlotB = $4
SerialPort1 = $5
FallbackRegion = 2
AgpCartAPath = $DIR/save/cart.gba
EnableCustomRTC = True
CustomRTCValue = 1000000000
BBA_MAC = 00:09:bf:01:02:03
BBA_BUILTIN_IP = 127.0.0.1
END
   a=$3
   b=$4
   sp1=$5
   shift 6
   if ! (cd "$DIR" && "$OUT/exidev$EXE" "$core" "$DIR/exi.dol" "$DIR/system" "$DIR/save" \
         "$a" "$b" "$sp1" "$@") > "$DIR/$run.txt" 2> "$DIR/$run.log"; then
      echo "exidev: FAIL ($run stopped; see $DIR/$run.txt and .log)"
      status=1
   fi
   rm -rf "$home.save"
   cp -r "$DIR/save" "$home.save"
}

# A, B, SP1 and the size of the cartridge's save: a memory card and a
# folder, the AD16, the GBA cartridge with each kind of save, the
# baseboard, the microphone, the USB Gecko, the broadband adapter on each
# network, but that of a new address each time for the odd ones only, the
# modem, and none
for set in "1 1 3 0" "8 4 6 0" "9 255 0 512" "9 8 255 8192" "9 4 3 32768" "7 0 6 0" \
   "255 255 5 0" "255 255 10 0" "255 255 11 0" "255 255 12 0" "255 255 13 0" "255 255 14 0"; do
   name=$(echo $set | tr ' ' '-')
   seed=1
   while [ "$seed" -le "$SEEDS" ]; do
      if [ -n "$REFERENCE" ] && [ "$set" != "255 255 14 0" ]; then
         play "$name-$seed" "$CORE" $set fuzz "$seed" "$ROUNDS"
         play "$name-$seed-reference" "$REFERENCE" $set fuzz "$seed" "$ROUNDS"
         if ! cmp -s "$DIR/$name-$seed.txt" "$DIR/$name-$seed-reference.txt"; then
            echo "exidev: FAIL (devices $name, seed $seed): not as the reference"
            status=1
         fi
         if ! diff -r -x Cache -x Logs -x '*.deleted' "$DIR/$name-$seed.save" \
               "$DIR/$name-$seed-reference.save" > "$DIR/$name-$seed.diff"; then
            echo "exidev: FAIL (devices $name, seed $seed): other files"
            status=1
         fi
      fi
      play "$name-$seed-wild" "$CORE" $set wild "$seed" "$ROUNDS"
      seed=$((seed + 1))
   done
done

# What is run ahead and taken back leaves nothing in the files or the devices
for set in "1 1 3 0" "8 4 6 0" "9 255 0 512" "9 4 3 32768" "7 0 6 0" "255 255 12 0" \
   "255 255 13 0"; do
   name=$(echo $set | tr ' ' '-')
   play "$name-plain" "$CORE" $set fuzz 1 "$ROUNDS"
   play "$name-ahead" "$CORE" $set ahead 1 "$ROUNDS"
   # the numbers events have in a state go on, so its hash is another one
   for run in "$name-plain" "$name-ahead"; do
      sed 's/ state .*//' "$DIR/$run.txt" > "$DIR/$run.same"
   done
   if ! cmp -s "$DIR/$name-plain.same" "$DIR/$name-ahead.same"; then
      echo "exidev: FAIL (devices $name): not the same after rounds that were taken back"
      status=1
   fi
   if ! diff -r -x Cache -x Logs -x '*.deleted' "$DIR/$name-plain.save" \
         "$DIR/$name-ahead.save" > "$DIR/$name-ahead.diff"; then
      echo "exidev: FAIL (devices $name): other files after rounds that were taken back"
      status=1
   fi
done

# A cartridge's save that the disk has no room for stays as it was
if [ "$(uname -s)" = Linux ]; then
   trap '' XFSZ
   export LARGEST=8192
   play full "$CORE" 9 255 0 32768 fuzz 1 "$ROUNDS"
   unset LARGEST
   trap - XFSZ
   if ! head -c 32768 "$HERE/memcard.c" | cmp -s - "$DIR/save/cart.sav"; then
      echo "exidev: FAIL (a cartridge's save without room for it)"
      status=1
   fi
fi

# In a netplay session no adapter has a network, so it is the same each time and for all
for set in "255 255 5 0" "255 255 10 0" "255 255 11 0" "255 255 12 0" "255 255 13 0"; do
   name=$(echo $set | tr ' ' '-')
   for run in netplay netplay-other; do
      NETPLAY=1
      export NETPLAY
      play "$name-$run" "$CORE" $set fuzz 3 "$ROUNDS"
      unset NETPLAY
   done
   if ! cmp -s "$DIR/$name-netplay.txt" "$DIR/$name-netplay-other.txt"; then
      echo "exidev: FAIL (devices $name): not the same twice in a netplay session"
      status=1
   fi
done

play mic "$CORE" 255 4 255 0 mic
play mic-ahead "$CORE" 255 4 255 0 mic-ahead
play mic-netplay "$CORE" 255 4 255 0 mic-netplay

# A state goes on in another session: what the devices were told is in it
play keep "$CORE" 1 4 6 0 keep "$DIR/state"
play resume "$CORE" 1 4 6 0 resume "$DIR/state"
if ! cmp -s "$DIR/keep.txt" "$DIR/resume.txt"; then
   echo "exidev: FAIL (a state in another session: $(cat "$DIR/resume.txt"), not" \
      "$(cat "$DIR/keep.txt"))"
   status=1
fi

# Two instances on this machine's segment: the second gets back all that it
# sends the first, its two addresses swapped
frames=40
rm -rf "$DIR/save" "$DIR/other"
mkdir -p "$DIR/save" "$DIR/other"
echo "echo 1000000" | "$OUT/exidev$EXE" "$CORE" "$DIR/exi.dol" "$DIR/system" "$DIR/other" \
   255 255 14 net > "$DIR/net-echo.txt" 2> "$DIR/net-echo.log" &
echoes=$!
n=0
until grep -q ready "$DIR/net-echo.txt" || [ $n -ge 30 ]; do
   sleep 1
   n=$((n + 1))
done
n=0
while [ $n -lt $frames ]; do
   # of 60 bytes and more, over the ends of the adapter's pages
   body=$(printf "%0$((92 + n * 74))d" $n)
   echo "send 0009bf0000020009bf00000188b5$body"
   # no more on the way than either adapter holds, however slow the other is
   echo "await $((n - 1))"
   n=$((n + 1))
done > "$DIR/net-in.txt"
echo "await $frames" >> "$DIR/net-in.txt"
"$OUT/exidev$EXE" "$CORE" "$DIR/exi.dol" "$DIR/system" "$DIR/save" 255 255 14 net \
   < "$DIR/net-in.txt" 2> "$DIR/net.log" | tr -d '\r' > "$DIR/net.txt" || true
kill $echoes
wait $echoes 2> /dev/null || true
sed -n 's/^send 0009bf0000020009bf000001/got 0009bf0000010009bf000002/p' "$DIR/net-in.txt" \
   > "$DIR/net-want.txt"
if ! grep '^got' "$DIR/net.txt" | cmp -s - "$DIR/net-want.txt"; then
   echo "exidev: FAIL (frames between two instances; see $DIR/net.txt)"
   status=1
fi
# More connections at once than the built-in network has, to its own port
# for UPnP, which takes them: those are passed over
n=0
while [ $n -lt 16 ]; do
   printf 'send ffffffffffff0009bf0102030800'
   printf '4500002800010000400600007f0000017f000001'
   printf '%04x076c000000010000000050022000%08x\nrun 1\n' $((7000 + n)) 0
   n=$((n + 1))
done > "$DIR/net-in.txt"
printf '[Core]\nBBA_BUILTIN_IP = 127.0.0.1\n' > "$DIR/save/User/Config/Dolphin.ini"
if ! "$OUT/exidev$EXE" "$CORE" "$DIR/exi.dol" "$DIR/system" "$DIR/save" 255 255 12 net \
   < "$DIR/net-in.txt" > "$DIR/many.txt" 2> "$DIR/many.log"; then
   echo "exidev: FAIL (more connections than there are; see $DIR/many.log)"
   status=1
fi

[ $status -eq 0 ] && echo "exidev: PASS"
exit $status
