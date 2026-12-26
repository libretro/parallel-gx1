#!/bin/sh
# Checks the C lines staged for a commit, or those changed since the commit
# that is passed, against Source/.clang-format; and that each file ends with
# a newline. As a pre-commit hook:
#   ln -s ../../Tools/lint.sh .git/hooks/pre-commit

fail=0

if [ $# -gt 0 ]; then
   out=$(git clang-format --diff --extensions c,h "$1") || fail=1
   files=$(git diff --name-only --diff-filter=ACMR "$1")
else
   out=$(git clang-format --diff --staged --extensions c,h) || fail=1
   files=$(git diff --name-only --diff-filter=ACMR --cached)
fi
case "$out" in
   diff*) printf '%s\n' "$out"; fail=1 ;;
esac

for f in $files; do
   case "$f" in
      Source/*.c|Source/*.h)
         if [ -n "$(tail -c 1 "$f")" ]; then
            echo "$f: no newline at the end"
            fail=1
         fi ;;
   esac
done
exit $fail
