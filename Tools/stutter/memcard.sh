#!/bin/sh
# A memory card for each game, across sessions and states: memcard.c
# writes a GameCube program that writes and reads the card in slot A, and
# runs it on the core step by step.
#
#    Tools/stutter/memcard.sh <core>
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to the memory cards, the EXI
# channels' savestates or the core's folders.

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
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/memcard$EXE" "$HERE/memcard.c" $LIBS

DIR=$OUT/memcard-run
rm -rf "$DIR"
mkdir -p "$DIR"
"$OUT/memcard$EXE" "$DIR/card.dol"
"$OUT/memcard$EXE" "$DIR/other.dol"

status=0

# play <folder> <shared> [step]...: a session of $content, its output in $got
content=card
play() {
   home=$DIR/$1
   shared=$2
   shift 2
   if [ ! -d "$home" ]; then
      mkdir -p "$home/system/parallel-gx1" "$home/save"
      # where it can be, a link: a copy for each of them fills a disk
      case "$EXE" in
         .exe) cp -r "$ROOT/Data/Sys" "$home/system/parallel-gx1/Sys" ;;
         *) ln -s "$ROOT/Data/Sys" "$home/system/parallel-gx1/Sys" ;;
      esac
   fi
   got=$(cd "$DIR" && "$OUT/memcard$EXE" "$CORE" "$DIR/$content.dol" "$home/system" \
      "$home/save" "$shared" "$@" 2>> "$DIR/log.txt") || got="$got (stopped)"
   got=$(echo "$got" | tr -d '\r')
}

check() { # <what> <is> <should be>
   if [ "$2" != "$3" ]; then
      echo "memcard: FAIL ($1): $2, not $3"
      status=1
   fi
}

cards() { ls "$DIR/$1/save" | grep -c '\.raw$' || true; }
page() { # <folder> <address> the byte there in the card's file
   od -A n -t x1 -j $(($2)) -N 1 "$DIR/$1"/save/card.*.raw | tr -d ' \n'
}

# A card that no game writes to makes no file, however many states have it,
# and User stays in the save directory
play a disabled read=0 run=5
check "files of a card only read" "$(cards a)" 0
check "User in the save directory" "$(ls -d "$DIR/a/save/User" 2> /dev/null)" "$DIR/a/save/User"
check "User's saves in the system directory" \
   "$(ls -d "$DIR/a/system/parallel-gx1/User/Wii" 2> /dev/null)" ""
play a disabled read=0 save=one run=5 save=one
serial=$got
check "files of a card in a state" "$(cards a)" 0

# It is the same card in a later session, before it has a file and after,
# which a state of an earlier one leaves in the slot
sleep 1
play a disabled read=0 load=one run=5 slot write=a000,1
check "a state before the first save" "$got" "$(printf '%s\nslot card' "$serial")"
check "files of a card written to" "$(cards a)" 1
check "size" "$(cat "$DIR"/a/save/card.*.raw | wc -c | tr -d " ")" 16777216
play a disabled read=0 save=two load=one run=5 slot run=70 slot load=two run=5 slot
check "states of one card" "$got" "$(printf '%s\nslot card\nslot card\nslot card' "$serial")"

# With a state of another card, a blank card becomes that one, once out of
# the slot
content=other
play o disabled read=0 save=one
serial=$got
content=card
play b disabled load=one run=5 slot save=out run=70 slot read=0 run=5
check "a state's card" "$got" "$(printf 'slot empty\nslot card\n%s' "$serial")"
play b disabled load=out run=5 slot run=70 slot read=0 write=a000,5a
check "a state made with the card out" "$got" "$(printf 'slot empty\nslot card\n%s' "$serial")"
check "the page it wrote" "$(page b 0xa000)" 5a

# What is written stays, whatever states are loaded around it: another
# card's state twice, the second while the slot is empty, then one made then
play c disabled write=a000,11
play c disabled load=one run=5 slot save=out2 load=one run=70 write=a000,22 load=out2 run=70 \
   read=a000 write=c000,33
check "the card after its slot was empty" "$got" \
   "$(printf 'slot empty\nread a000 22222222222222222222222222222222')"
check "the file's first page" "$(page c 0xa000)" 22
check "the file's second page" "$(page c 0xc000)" 33

# Pages written for longer than the card waits between writes to its file
# are all in it at the end, and in what the next session reads
play d disabled fill=a000,1200
bad=0
i=0
while [ $i -lt 1200 ]; do
   [ "$(page d $((0xa000 + i * 128)))" = "$(printf %02x $((i & 255)))" ] || bad=$((bad + 1))
   i=$((i + 37))
done
check "pages the file lacks" $bad 0
play d disabled read=2f780
check "the last page read back" "$got" "read 2f780 afafafafafafafafafafafafafafafaf"

# The shared card stays apart
play a disabled read=0
serial=$got
play a enabled read=0
check "files with shared cards" "$(cards a)" 1
check "the shared card is another" "$([ "$got" != "$serial" ] && echo yes)" yes

# In the shared card, a folder of a file for each save, a save has all its
# blocks, the running program's as well as another game's: when it is new,
# written again while and after its file is, and read in the next session
saved() { # <file> <first byte>: the blocks of the 12 that are not as saved
   k=0
   wrong=0
   while [ $k -lt 12 ]; do
      for at in 0 4096 8191; do
         [ "$(od -A n -t x1 -j $((64 + k * 8192 + at)) -N 1 "$1" 2> /dev/null | tr -d ' ')" = \
            "$(printf %02x $(($2 + k)))" ] || wrong=$((wrong + 1))
      done
      k=$((k + 1))
   done
   echo $wrong
}
for code in GAME ID-c; do
   play "e$code" enabled file=$code,12,10
   set -- "$DIR/e$code"/save/User/GC/*/"Card A"/*.gci
   check "files of a save by $code" "$#" 1
   check "size of a save by $code" "$(wc -c < "$1" | tr -d ' ')" 98368
   check "a save by $code" "$(saved "$1" 16)" 0
   play "e$code" enabled file=$code,12,20 file=$code,12,30 run=61 file=$code,12,40 run=200 \
      file=$code,12,50
   check "a save by $code written again" "$(saved "$1" 80)" 0
   # a page over the last byte of the first block, which was only read
   play "e$code" enabled read=bf80 write=bf80,77
   check "a page by $code after a read" \
      "$(od -A n -t x1 -j $((64 + 8191)) -N 1 "$1" | tr -d ' ')" 77
   play "e$code" enabled read=c000
   check "a save by $code read back" "$got" "read c000 51515151515151515151515151515151"
done

# A save whose data comes before its entry has all of it too. An entry that
# changes alone, and one that goes, reach the folder without the game ending.
play l enabled late=GAME,12,10
set -- "$DIR"/l/save/User/GC/*/"Card A"/*.gci
check "a save written before its entry" "$(saved "$1" 16)" 0
play l enabled file=GAME,12,20 run=200 stamp=GAME,12,12345678 run=200 die 2> /dev/null
check "a save's time" "$(od -A n -t x1 -j 40 -N 4 "$1" 2> /dev/null | tr -d ' ')" 12345678
check "its data" "$(saved "$1" 32)" 0
play l enabled file=GAME,12,20 run=200 delete run=200 die 2> /dev/null
check "a deleted save" "$(ls "$DIR"/l/save/User/GC/*/"Card A")" "$(basename "$1").deleted"

# Running ahead, what a frame wrote that is taken back is gone from either
# kind of card, and from its file, and what the others write is all there:
# with states that are the core's (held), with others (same), and with a
# second instance of the core, which has the same files
SECOND=$DIR/second.so
cp "$CORE" "$SECOND"
export SECOND AHEAD
for AHEAD in held same second; do
play "r$AHEAD" disabled write=a000,11 ahead write=a080,22 oops=a000,99 oops=c000,99 run=5 \
   read=a000 read=c000 write=a100,33 oops=a100,99 run=5
check "a card after writes taken back ($AHEAD)" "$got" "$(printf '%s\n%s' \
   'read a000 11111111111111111111111111111111' 'read c000 ffffffffffffffffffffffffffffffff')"
pages=
for at in 0xa000 0xa080 0xa100 0xc000; do
   pages=$pages$(page "r$AHEAD" $at)
done
check "its file ($AHEAD)" "$pages" 112233ff
play "r$AHEAD" disabled ahead fill=e000,300
bad=0
i=0
while [ $i -lt 300 ]; do
   [ "$(page "r$AHEAD" $((0xe000 + i * 128)))" = "$(printf %02x $((i & 255)))" ] || bad=$((bad + 1))
   i=$((i + 7))
done
check "pages the file lacks, written ahead ($AHEAD)" $bad 0
play "s$AHEAD" enabled ahead file=GAME,12,10 run=200 file=GAME,12,20 oops=c000,99 run=200
set -- "$DIR/s$AHEAD"/save/User/GC/*/"Card A"/*.gci
check "a save written while running ahead ($AHEAD)" "$(saved "$1" 32)" 0
play "s$AHEAD" enabled read=c000
check "it, read back ($AHEAD)" "$got" "read c000 21212121212121212121212121212121"
done

# What the first instance runs for the first time once the second is there is
# none of the other's business, nor the other way round
AHEAD=second
play x disabled ahead run=3 write=a000,11 oops=c000,99 read=a000
check "two instances with faults of their own" "$got" \
   "read a000 11111111111111111111111111111111"

# An older state leaves the card as it is, of either kind
AHEAD=same
play y disabled write=a000,11 old=a000,22 oops=a000,99 read=a000
check "a card after an older state" "$got" "read a000 22222222222222222222222222222222"
play z enabled file=GAME,12,10 run=200 old=c000,22 oops=c000,99 run=200 read=c000
check "a save after an older state" "$got" "read c000 22222222222222222222222222222222"
unset AHEAD

# The saves of a raw card that was there first are in the folder, and the card
# stays. Where the disk does not take one of them, none is, and the next session
# has them all but for what was saved since.
old_card() { # <folder>: with such a card
   play "$1" disabled read=0
   region=$(basename "$(dirname "$(ls -d "$DIR"/n0/save/User/GC/*/"Card A")")")
   mkdir -p "$DIR/$1/save/User/GC"
   "$OUT/memcard$EXE" "$DIR/$1/save/User/GC/MemoryCardA.$region.raw"
   set -- "$DIR/$1/save/User/GC/$region/Card A"
   folder=$1
}
old_saves() { # the blocks that are not as they were in the card's three saves
   echo "$(saved "$folder/01-GAME-file0.gci" 16) $(saved "$folder/01-GAME-file1.gci" 48)" \
      "$(saved "$folder/01-GAME-file2.gci" 80)"
}
play n0 enabled read=0
old_card m
play m enabled read=c000
check "an old card's saves" "$(old_saves)" "0 0 0"
check "the files of an old card" "$(ls "$folder" | wc -l | tr -d ' ')" 3
check "what is next to them" "$(ls "$(dirname "$folder")")" "Card A"
check "an old card after" "$(wc -c < "$DIR/m/save/User/GC/MemoryCardA.$region.raw" | tr -d ' ')" \
   524288

# What a power loss would leave of a card's file is what was saved, of either
# kind (powerloss.c). Where the disk does not take a save, its file stays as it
# was and nothing else is left there, and it is written again later.
if [ "$(uname -s)" = Linux ]; then
   $CC -std=c89 -pedantic -Wall -Wextra -O2 -shared -fPIC -o "$OUT/powerloss.so" \
      "$HERE/powerloss.c" -ldl
   export POWERLOSS=$DIR/left POWERLOSS_FAILS=0
   mkdir -p "$POWERLOSS"
   lossy() {
      LD_PRELOAD=$OUT/powerloss.so
      export LD_PRELOAD
      play "$@"
      unset LD_PRELOAD
   }
   left() { # <file>
      cmp -s "$1" "$POWERLOSS/$(basename "$1")" && echo all || echo "not all"
   }
   lossy p disabled write=a000,11
   set -- "$DIR"/p/save/card.*.raw
   check "a card after a power loss" "$(left "$1")" all
   lossy p disabled write=c000,22 run=1000 write=e000,33 run=5
   check "a card written twice after a power loss" "$(left "$1")" all
   POWERLOSS_FAILS=1
   lossy p disabled write=a000,44 run=1000
   check "a card the disk did not take at first" "$(left "$1") $(page p 0xa000)" "all 44"

   POWERLOSS_FAILS=0
   lossy q enabled file=GAME,12,10
   set -- "$DIR"/q/save/User/GC/*/"Card A"/*.gci
   check "a save after a power loss" "$(left "$1") $(saved "$1" 16)" "all 0"
   lossy q enabled file=GAME,12,20 run=200
   check "a save written again after a power loss" "$(left "$1") $(saved "$1" 32)" "all 0"
   POWERLOSS_FAILS=99
   lossy q enabled file=GAME,12,30 run=200
   check "a save the disk does not take" "$(left "$1") $(saved "$1" 32)" "all 0"
   check "the files there" "$(ls "$(dirname "$1")")" "$(basename "$1")"
   POWERLOSS_FAILS=1
   lossy q enabled file=GAME,12,40 run=200
   check "a save the disk did not take at first" "$(left "$1") $(saved "$1" 64)" "all 0"

   # the first and the third of the three files, then the next session's
   old_card w
   POWERLOSS_FAILS=1
   lossy w enabled file=GAME,12,70 run=200
   check "the files of an old card the disk did not take" "$(ls "$folder")" 01-GAME-file.gci
   check "what says so" "$(ls "$(dirname "$folder")")" "$(printf 'Card A\nCard A.unfinished')"
   POWERLOSS_FAILS=0
   rm -f "$POWERLOSS"/*
   lossy w enabled read=0
   check "an old card's saves the next time" "$(old_saves)" "0 0 0"
   check "what was saved before" "$(saved "$folder/01-GAME-file.gci" 112)" 0
   check "nothing says so any more" "$(ls "$(dirname "$folder")")" "Card A"
   for k in 0 1 2; do
      check "an old card's save $k after a power loss" "$(left "$folder/01-GAME-file$k.gci")" all
   done
   unset POWERLOSS POWERLOSS_FAILS
fi

# Who joins a netplay session has the host's card, of either kind whatever
# its own is, and nothing of it gets into its own files. What was written
# last before is in them.
export NETPLAY
for kinds in "disabled disabled" "enabled enabled" "disabled enabled" "enabled disabled"; do
   kind=${kinds% *}-${kinds#* }
   NETPLAY=host
   play "host-$kind" "${kinds% *}" file=GAME,12,10 run=200 write=3c000,5a "save=state-$kind" \
      write=c000,44 "load=state-$kind" read=c000
   check "the host's own state ($kind)" "$got" "read c000 44444444444444444444444444444444"
   NETPLAY=client
   play "client-$kind" "${kinds#* }" file=GAME,12,20 "load=state-$kind" slot read=c000 \
      read=3c000 run=70 slot write=c000,77 run=1000 read=c000
   check "the host's card ($kind)" "$got" "$(printf '%s\n%s\n%s\n%s\n%s' 'slot card' \
      'read c000 11111111111111111111111111111111' 'read 3c000 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a' \
      'slot card' 'read c000 77777777777777777777777777777777')"
   play "client-$kind" "${kinds#* }" read=c000 read=3c000
   check "the client's own card after ($kind)" "$got" "$(printf '%s\n%s' \
      'read c000 21212121212121212121212121212121' 'read 3c000 ffffffffffffffffffffffffffffffff')"
done
unset NETPLAY

# Nothing a program writes ends the core: a block no save has keeps what is
# written, and one past the card's end is passed over. Nor does a folder
# that cannot be made.
play n enabled write=20000,5a write=1fe0000,77 read=20000
check "a block no save has" "$got" "read 20000 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a"
folder=$(ls -d "$DIR"/n/save/User/GC/*/"Card A")
rm -r "$folder"
echo > "$folder"
mkdir -p "$folder.original/full"
play n enabled write=20000,5a read=20000
check "a card without its folder" "$got" "read 20000 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a"

[ $status -ne 0 ] || echo "memcard: PASS"
exit $status
