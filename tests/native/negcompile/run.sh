#!/bin/bash
# The rules the compiler enforces, proved from the other side: each neg_*.cpp breaks one
# rule and must be refused, for the stated reason, by clang and by the embedded GCC.
# control.cpp does the same things properly and must compile, so a refusal cannot come
# from a broken include path or flag.
#
# A probe names its reason in its first lines:
#   // EXPECT: <extended regex that the compiler's output must match>
#   // FLAGS: <extra compiler flags>          (optional)
# Environment: CXX (clang++), GXX (the embedded g++ with its arch flags), FLAGS.
set -u
cd "$(dirname "$0")"
here=$(pwd)
cd ../../..
# Where the one scratch file goes. VT_BUILD names another build directory than the usual one.
out="${VT_BUILD:-$here/../build}"
mkdir -p "$out"
fail=0
count=0

# Not a compile rule, and kept here with them: who may ask for leave to reach a secret.
# SecretGate::grant is the one place a SecretPass comes from (components/visonic_core/vc_map.h).
# Every file under components/ that calls it is on this list, with its reason. A new caller
# is a decision about the alarm's codes: add it here in the same change, on purpose.
#   vc_map.cpp    the table's self-test: it checks that each flagged row is refused by address
allowed_grants="components/visonic_core/vc_map.cpp"
grants=$(grep -l -r 'SecretGate::grant(' components --include='*.cpp' --include='*.h' | sort | tr '\n' ' ')
for file in $grants; do
  case " $allowed_grants " in
    *" $file "*) ;;
    *)
      echo "negcompile: $file calls SecretGate::grant and is not on the list in tests/native/negcompile/run.sh" >&2
      fail=1
      ;;
  esac
done
[ -n "$grants" ] || { echo "negcompile: no caller of SecretGate::grant was found, so the list check looked at nothing" >&2; fail=1; }
for compiler in "$CXX" "$GXX"; do
  name=$(basename "${compiler%% *}")
  if ! $compiler $FLAGS -fsyntax-only "$here/control.cpp" 2> "$out/negcompile.err"; then
    echo "negcompile: control.cpp must compile with $name and does not:" >&2
    head -20 "$out/negcompile.err" >&2
    fail=1
  fi
  for probe in "$here"/neg_*.cpp; do
    expect=$(sed -n 's|^// EXPECT: ||p' "$probe" | head -1)
    extra=$(sed -n 's|^// FLAGS: ||p' "$probe" | head -1)
    if [ -z "$expect" ]; then
      echo "negcompile: $(basename "$probe") has no EXPECT line" >&2
      fail=1
      continue
    fi
    count=$((count + 1))
    if $compiler $FLAGS $extra -fsyntax-only "$probe" 2> "$out/negcompile.err"; then
      echo "negcompile: $(basename "$probe") COMPILED with $name. The rule it breaks is no longer enforced." >&2
      fail=1
    elif ! grep -E -q "$expect" "$out/negcompile.err"; then
      echo "negcompile: $(basename "$probe") was refused by $name, but not for the expected reason ($expect):" >&2
      head -12 "$out/negcompile.err" >&2
      fail=1
    fi
  done
done
rm -f "$out/negcompile.err"
[ "$fail" -eq 0 ] || exit 1
echo "negcompile: $count refusals, each for the stated reason; the control compiles with both compilers; SecretGate::grant is called only from: $grants"
