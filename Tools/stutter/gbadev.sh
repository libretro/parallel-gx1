#!/bin/sh
# A GBA on the link cable and in the GB Player, and commands that a
# controller does not know: gbadev.c writes the programs of both consoles
# and runs them on the core.
#
#    Tools/stutter/gbadev.sh <core> [reference core] [seeds]
#
# With a reference, what the GBAs answer, the GB Player's picture and sound,
# and the states have to be the same on both. Without one, or besides, the
# GBAs answer, no command stops the core, and a state of a GB Player that is
# on goes on where it is off.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to the serial interface, the
# high speed port or the emulated GBA.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
SEEDS=${3:-2}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
ROUNDS=${ROUNDS:-150}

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
   -o "$OUT/gbadev$EXE" "$HERE/gbadev.c" $LIBS

DIR=$OUT/gbadev-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/gbadev$EXE" "$DIR/gbadev.dol" "$DIR/gbadev.gba" "$DIR/saves.gba" \
   "$DIR/window.gb"
rom=gbadev
game=gbadev.gba

status=0

# play <name> <core> <mode> [seed] [rounds] [state]: from a new save
# directory, what it prints in $DIR/<name>.txt
play() {
   name=$1
   core=$2
   shift 2
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   cat > "$DIR/save/User/Config/Dolphin.ini" << END
[Core]
EnableCustomRTC = True
CustomRTCValue = 1000000000
[GBA]
Rom2 = $DIR/$rom.gba
Rom3 = $DIR/gbadev.gba
END
   if ! (cd "$DIR" && "$OUT/gbadev$EXE" "$core" gbadev.dol "$DIR/$game" "$DIR/system" \
         "$DIR/save" "$@") > "$DIR/$name.txt" 2> "$DIR/$name.log"; then
      echo "gbadev: FAIL ($name; see $DIR/$name.txt and .log)"
      status=1
   fi
}

play pad "$CORE" pad
play motor "$CORE" motor
# What is answered, and the GB Player's pictures, are the same where a frontend
# runs a frame ahead each time, those of a Game Boy's game with a window too.
# So is the sound, but for its rounding.
for run in "link gbadev.gba" "player gbadev.gba" "player window.gb"; do
   mode=${run% *}
   game=${run#* }
   play "$mode-plain" "$CORE" $mode 1 "$ROUNDS" plain.state
   RUN_AHEAD=1
   export RUN_AHEAD
   play "$mode-ahead" "$CORE" $mode 1 "$ROUNDS" ahead.state
   unset RUN_AHEAD
   for run in "$mode-plain" "$mode-ahead"; do
      sed 's/ sound [0-9a-f]*//;s/ state [0-9a-f]*//' "$DIR/$run.txt" > "$DIR/$run.same"
   done
   if ! cmp -s "$DIR/$mode-plain.same" "$DIR/$mode-ahead.same"; then
      echo "gbadev: FAIL ($mode, $game): not the same run ahead"
      status=1
   fi
done
game=gbadev.gba
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   for mode in link player; do
      play "$mode-$seed" "$CORE" $mode "$seed" "$ROUNDS" "player-$seed.state"
      [ -n "$REFERENCE" ] || continue
      play "$mode-$seed-reference" "$REFERENCE" $mode "$seed" "$ROUNDS" reference.state
      # how much of the GBAs' sound a field has is up to their threads
      for run in "$mode-$seed" "$mode-$seed-reference"; do
         sed '/port/s/ sound [0-9a-f]*//' "$DIR/$run.txt" > "$DIR/$run.same"
      done
      if ! cmp -s "$DIR/$mode-$seed.same" "$DIR/$mode-$seed-reference.same"; then
         echo "gbadev: FAIL ($mode, seed $seed): not as the reference"
         status=1
      fi
   done
   play "resume-$seed" "$CORE" resume "$seed" 1 "player-$seed.state"
   seed=$((seed + 1))
done

# What a game saved last is in the file however soon after that it ends, and
# what it saved in frames that are taken back is not
rom=saves
for run in "save 40" "save 44" "save-ahead 40"; do
   what=$(echo "$run" | tr ' ' '-')
   play "$what" "$CORE" ${run% *} 1 "${run#* }"
   find "$DIR/save" -name saves.srm -exec cp {} "$DIR/$what.srm" \;
done
if [ ! -s "$DIR/save-40.srm" ] || cmp -s "$DIR/save-40.srm" "$DIR/save-44.srm"; then
   echo "gbadev: FAIL: the file does not have what was saved last"
   status=1
fi
if ! cmp -s "$DIR/save-40.srm" "$DIR/save-ahead-40.srm"; then
   echo "gbadev: FAIL: the file has what was taken back"
   status=1
fi

# A power loss soon after has it too (powerloss.c)
if [ "$(uname -s)$RUN" = Linux ]; then
   $CC -std=c89 -pedantic -Wall -Wextra -O2 -shared -fPIC -o "$OUT/powerloss.so" \
      "$HERE/powerloss.c" -ldl
   export POWERLOSS=$DIR/left
   mkdir -p "$POWERLOSS"
   LD_PRELOAD=$OUT/powerloss.so
   export LD_PRELOAD
   play save-left "$CORE" save 1 40
   unset LD_PRELOAD POWERLOSS
   if ! cmp -s "$DIR/save-40.srm" "$DIR/left/saves.srm"; then
      echo "gbadev: FAIL: a power loss takes what was saved last"
      status=1
   fi
fi

# Who joins a netplay session has what the host's GBA saved, and his own file
# is as it was
play save-host "$CORE" save-host 1 300 shared.state
find "$DIR/save" -name saves.srm -exec cp {} "$DIR/shared.state.srm" \;
play save-client "$CORE" save-client 1 40 shared.state
find "$DIR/save" -name saves.srm -exec cp {} "$DIR/save-client.srm" \;
if ! cmp -s "$DIR/save-40.srm" "$DIR/save-client.srm"; then
   echo "gbadev: FAIL: the host's save is in the client's file"
   status=1
fi

[ $status -eq 0 ] && echo "gbadev: PASS"
exit $status
