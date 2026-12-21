#!/bin/bash
# The build rules, tested from both sides. Every file in validate/ names the rule it is
# about on its "# RULE:" line: R1 to R22 of docs/design/yaml-schema.md section 2, R23 (a
# build secret on a device build comes through the secrets file, new and not in that
# document yet), CODES for the shape of the build secrets, CHECK-g, CHECK-h and CHECK-l
# for the checks of docs/design/safety-gates.md section 5 that have no rule number, SCHEMA
# for the rest.
#
#   validate/bad-*.yaml  breaks one rule. `esphome config` must refuse it with the message
#                        on its "# EXPECT:" line.
#   validate/ok*.yaml    must be accepted.
#
# Every rule from R1 to R23 must have at least one file of each kind, or this script fails.
# Two cases are written here and not kept as files: a host build that uses a secrets file,
# and one that takes a code from the environment (rule R18). They are made in build/ for
# the run, with a secrets file of dummy values beside them.
#
# The device cases take their build secrets through `!secret`, as rule R23 demands, from
# the dummy secrets file that esphome.sh writes into build/secrets/ on every call.
#
# Last, secrets_hidden.sh: no build secret is printed or written by `esphome config`,
# however it was written in the YAML and whether the configuration is accepted or refused.
#
# `esphome config` only checks a configuration. Nothing is compiled.
set -u
cd "$(dirname "$0")"
mkdir -p build
fail=0
bad=0
ok=0
accept() { # accept <file>
  if ./esphome.sh config "$1" > build/validate.out 2>&1; then
    ok=$((ok + 1))
  else
    echo "validate: $1 must be accepted and was refused:" >&2
    grep -v '^INFO' build/validate.out | head -12 >&2
    fail=1
  fi
}
refuse() { # refuse <file> <expected message, a regex>
  if ./esphome.sh config "$1" > build/validate.out 2>&1; then
    echo "validate: $1 was ACCEPTED. The rule it breaks is not enforced." >&2
    fail=1
  elif ! grep -q -E "$2" build/validate.out; then
    echo "validate: $1 was refused, but not for the expected reason ($2):" >&2
    grep -v '^INFO' build/validate.out | head -12 >&2
    fail=1
  else
    bad=$((bad + 1))
  fi
}

for file in validate/ok*.yaml vcore-host.yaml vcore-host-guard.yaml vcore-host-observer.yaml vcore-esp32.yaml vcore-esp32-observer.yaml; do
  accept "$file"
done
for file in validate/bad-*.yaml; do
  expect=$(sed -n 's/^# EXPECT: //p' "$file" | head -1)
  if [ -z "$expect" ]; then
    echo "validate: $file has no '# EXPECT:' line" >&2
    fail=1
    continue
  fi
  refuse "$file" "$expect"
done

# Rule R18, first half: a host build may not take a value from a secrets file. The tag is
# put together here so that no file of this repo holds it.
tag='!'secret
gen=build/validate-r18
rm -rf "$gen"
mkdir -p "$gen"
printf 'dummy_code: "1234"\n' > "$gen/secrets.yaml"
sed -e "s|path: ../../../components|path: ../../../../components|" -e "s|user_code: \"1234\"|user_code: $tag dummy_code|" \
  validate/ok-host-cloud-loopback.yaml > "$gen/bad-host-secret.yaml"
grep -q "$tag dummy_code" "$gen/bad-host-secret.yaml" || { echo "validate: could not make the R18 case" >&2; fail=1; }
refuse "$gen/bad-host-secret.yaml" "a host build must not use .secret"
r18_bad=1
# The same rule for a value taken from the environment. The variable is not set: the YAML
# gives the dummy as its default.
sed -e "s|path: ../../../components|path: ../../../../components|" -e "s|user_code: \"1234\"|user_code: !env_var VCORE_NO_SUCH_VARIABLE 1234|" \
  validate/ok-host-cloud-loopback.yaml > "$gen/bad-host-env.yaml"
grep -q "env_var" "$gen/bad-host-env.yaml" || { echo "validate: could not make the R18 environment case" >&2; fail=1; }
refuse "$gen/bad-host-env.yaml" "a host build must not use .secret or .env_var"

# No rule without a test on each side.
# R11 is retired: it guarded one house's node name and build path, and left the public code.
for n in $(seq 1 23); do
  rule="R$n"
  [ "$rule" = R11 ] && continue
  has() { grep -l -E "^# RULE: (.* )?$rule( |\$)" $1 2>/dev/null | head -1; }
  [ -n "$(has 'validate/ok*.yaml')" ] || { echo "validate: rule $rule has no accepted case (validate/ok*.yaml with '# RULE: $rule')" >&2; fail=1; }
  if [ -z "$(has 'validate/bad-*.yaml')" ] && ! { [ "$rule" = R18 ] && [ "$r18_bad" = 1 ]; }; then
    echo "validate: rule $rule has no refused case (validate/bad-*.yaml with '# RULE: $rule')" >&2
    fail=1
  fi
done

# A refusal about a secret must not repeat the secret. These cases hold a wrong value each:
# the message this component adds says what is wrong and never what was given, and the
# block ESPHome prints under it holds `(hidden)` where the value stood. That holds for a
# value from a secrets file as well, and for one that YAML read as a number (ESPHome
# shows the NAME of a secret only when its value is text: a number it would print).
for file in validate/bad-user-code-not-digits.yaml validate/bad-download-code-short.yaml validate/bad-panel-id-shape.yaml validate/bad-endpoint-token-short.yaml validate/bad-user-code-as-number.yaml; do
  ./esphome.sh config "$file" > build/validate.out 2>&1
  if ! grep -E "(panel\.|captures\.endpoint\.)[a-z_.]+ must be" build/validate.out | grep -q "The value is not shown here"; then
    echo "validate: the refusal of $file does not carry the component's own message" >&2
    fail=1
  fi
  if grep -q -E "12A4|\b567\b|1A2B3\b|too-short|: 1234\b" build/validate.out; then
    echo "validate: the refusal of $file shows the value it refused" >&2
    fail=1
  fi
done

rm -f build/validate.out
[ "$fail" -eq 0 ] || exit 1
echo "validate: $bad configurations refused, each for the stated reason; $ok accepted; every rule R1 to R23 has a case on each side"
./secrets_hidden.sh
