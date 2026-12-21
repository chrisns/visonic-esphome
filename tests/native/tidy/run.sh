#!/bin/bash
# clang-tidy's two coroutine checks (reference parameters, capturing lambda coroutines).
# The real sources must be clean. The planted file must give exactly two findings: if it
# does not, the checks have stopped working and a clean result means nothing.
#   tidy/run.sh <source files...>      Environment: LLVM (bin directory), FLAGS.
set -u
here=$(cd "$(dirname "$0")" && pwd)
tidy="$LLVM/clang-tidy"
checks='-*,cppcoreguidelines-avoid-reference-coroutine-parameters,cppcoreguidelines-avoid-capturing-lambda-coroutines'
fail=0
for file in "$@"; do
  if ! "$tidy" --quiet -checks="$checks" -warnings-as-errors='*' "$file" -- $FLAGS > "$here/../build/tidy.out" 2>&1; then
    echo "tidy: $file" >&2
    cat "$here/../build/tidy.out" >&2
    fail=1
  fi
done
found=$("$tidy" --quiet -checks="$checks" "$here/banned.cpp" -- $FLAGS 2>/dev/null | grep -c "warning: .*cppcoreguidelines-avoid-" || true)
rm -f "$here/../build/tidy.out"
if [ "$found" -ne 2 ]; then
  echo "tidy: the guard is broken: expected 2 findings in tidy/banned.cpp, got $found" >&2
  fail=1
fi
[ "$fail" -eq 0 ] || exit 1
echo "tidy: $# files clean; both banned patterns in tidy/banned.cpp are found"
