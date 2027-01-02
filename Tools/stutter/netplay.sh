#!/bin/sh
# Two of the core in a netplay session, as RetroArch has them for a state this
# large: who joins loads the host's state, and both run the same fields from
# there. netplay.c writes a program that gives the GPU work and counts until it
# is done, and runs it on the core.
#
#    Tools/stutter/netplay.sh <core>
#
# The console's RAM has to be the same on both after each field, on one core and
# on two, and where who joins has other settings, controllers or mappings than
# the host, or either changes a setting on the way. Of those that only a start
# of the game changes he is told.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. FIELDS (120) is how many are compared. By hand, for any
# change to the FIFO, to the timing or to what a state has.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FIELDS=${FIELDS:-120}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/netplay$EXE" "$HERE/netplay.c" $LIBS

DIR=$OUT/netplay-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/netplay$EXE" "$DIR/netplay.dol"
"$OUT/netplay$EXE" "$DIR/wii.dol" wii

status=0
program=netplay.dol

# play <host|client> <name> [option=value]...: a hash for each field in <name>-<who>.txt
play() {
   who=$1
   name=$2
   shift 2
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   if ! (cd "$DIR" && "$OUT/netplay$EXE" "$CORE" "$program" "$DIR/system" "$DIR/save" \
         "$who" netplay.state "$FIELDS" "$@") > "$DIR/$name-$who.txt" 2> "$DIR/$name-$who.log"
   then
      echo "netplay: FAIL ($name, the $who; see $DIR/$name-$who.txt and .log)"
      status=1
   fi
}

# session <name> "[the host's option=value]..." "[the client's]..."
session() {
   play host "$1" $2
   play client "$1" $3
   if ! cmp -s "$DIR/$1-host.txt" "$DIR/$1-client.txt"; then
      echo "netplay: FAIL ($1): not the same on both; see $DIR/$1-host.txt and -client.txt"
      status=1
   fi
   if ! cmp -s "$DIR/netplay.state.host" "$DIR/netplay.state.client"; then
      echo "netplay: FAIL ($1): the settings or the controllers are not the host's"
      status=1
   fi
   # the program does go on
   if [ "$(awk '{ print $2 }' "$DIR/$1-host.txt" | sort -u | wc -l)" -le $((FIELDS / 2)) ]; then
      echo "netplay: FAIL ($1): nothing happened"
      status=1
   fi
}

one=dolphin_main_cpu_thread=disabled
two=dolphin_main_cpu_thread=enabled
session one-core $one $one
session two-cores $two $two
for more in dolphin_efb_to_texture=disabled dolphin_sync_gpu=enabled; do
   session "two-cores-${more%=*}" "$two $more" "$two $more"
done

# Other settings, and the host's changed on the way, which waits
fast=dolphin_cpu_clock_rate=1.50
session hosts-clock "$one $fast" "$one"
session clients-clock "$two" "$two $fast dolphin_cheats_enabled=enabled"
session clock-changed "$one +$fast" "$one +dolphin_cpu_clock_rate=0.50"

# What the CPU reads of the picture, which the GPU draws meanwhile
reads="dolphin_efb_access_enable=enabled dolphin_efb_to_texture=disabled"
session reads "$one $reads" "$one"
session reads-two "$two $reads" "$two"
later="$reads dolphin_efb_access_defer_invalidation=enabled"
session reads-later "$one $later" "$one dolphin_efb_access_tile_size=8"
session reads-later-two "$two $later" "$two dolphin_efb_access_tile_size=8"

# He is told where the game reads a picture that he draws otherwise
play host picture "$one" dolphin_efb_access_enable=enabled
play client picture "$one" dolphin_efb_scale=2 dolphin_fast_depth_calculation=disabled
if ! grep "reads its own picture" "$DIR/picture-client.log" \
      | grep -q "as he has them: Internal Resolution, Fast Depth Calculation$"; then
   echo "netplay: FAIL: the client was not told that his picture is another one"
   status=1
fi

# Who joins is in another time zone, so his clock was another one
session time-zone "$one TZ=JST-9" "$one TZ=UTC0"

# The players hold this and that, and who joins has other controllers than the host
session pads "$one port0=1 port1=1" "$one port1=1 port2=1"
if [ "$(awk '{ print $4 }' "$DIR/pads-host.txt" | sort -u | wc -l)" -le $((FIELDS / 10)) ]; then
   echo "netplay: FAIL (pads): nobody held anything"
   status=1
fi

play client other-cores dolphin_main_cpu_thread=enabled dolphin_cpu_core=5
for what in "Dual Core Mode (disabled)" "CPU Core (the JIT)"; do
   if ! grep -Fq "$what" "$DIR/other-cores-client.log"; then
      echo "netplay: FAIL: the client was not told that the host has $what"
      status=1
   fi
done

session pads-two "$two port0=1 port1=1 port3=1" "$two"

# Wii Remotes: each side has other options for them, and only one has sensors
program=wii.dol
aim="dolphin_ir_mode=0 dolphin_ir_offset=7 dolphin_ir_yaw=33 dolphin_swing_angle=45"
other="dolphin_ir_mode=2 dolphin_ir_offset=3 dolphin_sensor_bar_position=1"
for set in "remote|port0=257 $aim|port0=257 $other" \
      "nunchuk|port0=769 port1=513 $aim|port0=257 $other sensors=2" \
      "sensors|port0=257 port1=513 sensors=1 $aim|port1=1025 $other" \
      "mouse|port0=769 port2=1025 $other|$aim sensors=1"; do
   host=${set#*|}
   session "${set%%|*}" "$one ${host%%|*}" "$one ${host#*|}"
   # neither the sensors nor the mouse is one for the others
   if grep -aq 'Accel[XYZ]\|Gyro[XYZ]\|Pointer' "$DIR/netplay.state.host"; then
      echo "netplay: FAIL (${set%%|*}): the others do not get what the host maps"
      status=1
   fi
   if ! grep -aq 'Total Yaw\|Vertical Offset' "$DIR/netplay.state.host"; then
      echo "netplay: FAIL (${set%%|*}): no mappings for who joins"
      status=1
   fi
done

play client other-ports $one dolphin_alt_gc_ports_on_wii=enabled
if ! grep -q "has no ports 5 to 8" "$DIR/other-ports-client.log"; then
   echo "netplay: FAIL: the client was not told that the host has no ports 5 to 8"
   status=1
fi

[ $status -eq 0 ] && echo "netplay: PASS"
exit $status
