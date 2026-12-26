#!/bin/sh
# Sets the year in a file's license header to that of the first commit that
# touched it, and adds the header where there is none. For the whole core:
#   git ls-files 'Source/*.[ch]' | xargs -n1 Tools/update-license-headers.sh

file=$1
year=$(git log --diff-filter=A --follow --format=%ad --date=short "$file" | tail -n1 | cut -d- -f1)
[ -n "$year" ] || exit 1
tmp=$(mktemp) || exit 1
if head -n1 "$file" | grep -q Copyright; then
   sed "1s/Copyright [0-9-]* Dolphin/Copyright $year Dolphin/" "$file" > "$tmp"
else
   printf '/* Copyright %s Dolphin Emulator Project\n * SPDX-License-Identifier: GPL-2.0-or-later */\n\n' \
      "$year" > "$tmp"
   cat "$file" >> "$tmp"
fi
cat "$tmp" > "$file"
rm -f "$tmp"
