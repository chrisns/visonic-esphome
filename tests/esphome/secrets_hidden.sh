#!/bin/bash
# No build secret of the visonic component is ever printed or written by `esphome config`,
# whatever the YAML wrote and whether the configuration is accepted or refused
# (security review B2, safety rule S6).
#
# Each case is a configuration made here, in build/secrets-hidden/, from validate/base.yaml
# (a device build) or from a host configuration, with a secrets file of made-up values
# beside it. The values are written the ways a person writes them: in quotes, without
# quotes (YAML then reads a number), with a leading zero (YAML reads base 8, or text, by
# the digits), as a float. Some cases are accepted, some refused for the secret itself,
# some refused for something else in the block, which makes ESPHome print the whole block.
#
# After every case, everything the run printed and every file it wrote is searched for
# every made-up value: as it was written, and as YAML read it. One hit fails the test.
#
#   secrets_hidden.sh              the component of this repo
#   COMPONENTS=<dir> secrets_hidden.sh   another copy of components/, to show a version
#                                  that leaks being caught
set -u
cd "$(dirname "$0")"
here=$(pwd)
components="${COMPONENTS:-$here/../../components}"
work=build/secrets-hidden
rm -rf "$work"
mkdir -p "$work"
fail=0
tag='!'secret   # put together here, so that no committed YAML of this repo holds the tag with a real name

# The made-up values. None of them is a fixture value, so a hit cannot be a coincidence
# with something the build prints anyway.
cat > "$work/secrets.yaml" <<'YAML'
h_user_quoted: "4917"
h_download_quoted: "8A3F"
h_panel_quoted: "7C91E4"
h_token: "hid-token-zz91kq07-zz91kq07"
h_key: "5e9a13c7d2b84f60a1c3e5f708192a3b"
h_user_unquoted: 4917
h_user_octal: 0647
h_user_zero_text: 0895
h_download_unquoted: 5913
h_panel_unquoted: 739154
h_user_float: 49.17
h_user_wrong: "49x7"
YAML
# Every way one of those can show: as written, and as YAML read it (0647 is 423 in base 8).
needles='4917|8A3F|8a3f|7C91E4|7c91e4|zz91kq07|5e9a13c7|5E9A13C7|0647|\b423\b|0895|5913|739154|49\.17|49x7'

device_yaml() { # device_yaml <file> <panel lines> [more YAML, laid over the first as a package is]
  local base="${1%.yaml}.base.yaml"
  sed -e "s|path: ../../../components|path: $components|" -e "s|path: stub_components|path: $here/validate/stub_components|" \
    -e '/<<: !include ..\/build\/secrets\/codes.yaml/d' validate/base.yaml > "$work/$base"
  python3 -B - "$work/$base" "$work/$1" "$2" "${3:-}" <<'PY'
import os, sys
base, main, panel, extra = sys.argv[1:5]
text = open(base).read()
marker = "  panel:\n"
assert text.count(marker) == 1, "validate/base.yaml has changed shape"
open(base, "w").write(text.replace(marker, marker + "".join(f"    {line}\n" for line in panel.split(";") if line)))
with open(main, "w") as out:
    out.write(f"packages:\n  base: !include {os.path.basename(base)}\n")
    out.write(extra.replace(";", "\n") + "\n" if extra else "")
PY
}
host_yaml() { # host_yaml <file> <panel lines>
  {
    printf 'esphome:\n  name: vcore-hidden-host\n  friendly_name: Vcore hidden host\nhost:\nexternal_components:\n  - source:\n      type: local\n      path: %s\nlogger:\n  level: DEBUG\nvisonic:\n  host_serial:\n    port: 6570\n  panel:\n' "$components"
    printf '%s\n' "$2" | tr ';' '\n' | sed 's/^/    /'
  } > "$work/$1"
}

run_case() { # run_case <name> <accepted|refused> <regex the output must hold> [esphome arguments]
  local name="$1" want="$2" must="$3"
  shift 3
  local out="$work/$name.out"
  if ./esphome.sh config "$@" "$work/$name.yaml" > "$out" 2>&1; then got=accepted; else got=refused; fi
  if [ "$got" != "$want" ]; then
    echo "secrets-hidden: $name was $got, expected $want:" >&2
    grep -v '^INFO' "$out" | grep -v -E "$needles" | head -8 >&2
    fail=1
  fi
  if ! grep -q -E "$must" "$out"; then
    echo "secrets-hidden: $name: the output does not hold what it should ($must)" >&2
    fail=1
  fi
  # What was printed, and everything the run wrote (ESPHome keeps the validated configuration).
  local hits
  hits=$(grep -r -l -I -E "$needles" "$out" "$work/.esphome" 2>/dev/null | grep -v '/secrets.yaml$' || true)
  if [ -n "$hits" ]; then
    echo "secrets-hidden: $name: A SECRET IS SHOWN. Files that hold one of the made-up values:" >&2
    echo "$hits" | sed 's/^/  /' >&2
    # The lines, with the values themselves blanked: this script must not print them either.
    grep -h -n -E "$needles" $hits 2>/dev/null | sed -E "s/(${needles//\\b/})/<THE VALUE>/g" | head -4 | cut -c1-160 | sed 's/^/    /' >&2
    fail=1
  fi
  cases=$((cases + 1))
}
cases=0

# ---- device builds, every value through the secrets file
good="download_code: $tag h_download_quoted;user_code: $tag h_user_quoted;panel_id: $tag h_panel_quoted"
device_yaml quoted.yaml "$good" "visonic:;  cloud:;    $(echo "encryption_key: $tag h_key");  captures:;    endpoint:;      enabled: true;      token: $tag h_token;time:;  - platform: sntp"
run_case quoted accepted 'download_code: \(hidden\)'
sed 's/quoted.base.yaml/quoted.base.yaml/' "$work/quoted.yaml" > "$work/quoted-shown.yaml"
run_case quoted-shown accepted 'token: \(hidden\)' --show-secrets
device_yaml zero-text.yaml "download_code: $tag h_download_quoted;user_code: $tag h_user_zero_text"
run_case zero-text accepted 'user_code: \(hidden\)'
device_yaml unquoted.yaml "download_code: $tag h_download_quoted;user_code: $tag h_user_unquoted"
run_case unquoted refused 'panel.user_code must be written as text'
device_yaml octal.yaml "download_code: $tag h_download_quoted;user_code: $tag h_user_octal"
run_case octal refused 'panel.user_code must be written as text'
device_yaml float.yaml "download_code: $tag h_download_quoted;user_code: $tag h_user_float"
run_case float refused 'panel.user_code must be written as text'
device_yaml all-numbers.yaml "download_code: $tag h_download_unquoted;user_code: $tag h_user_unquoted;panel_id: $tag h_panel_unquoted"
run_case all-numbers refused 'panel.download_code must be written as text'
device_yaml wrong-shape.yaml "download_code: $tag h_download_quoted;user_code: $tag h_user_wrong"
run_case wrong-shape refused 'panel.user_code must be exactly 4 digits'
# Something else in the block is wrong: ESPHome prints the whole block, secrets and all.
device_yaml other-fault.yaml "$good" "visonic:;  zones:;    slots: 999"
run_case other-fault refused 'download_code: \(hidden\)'
# The block written as a list (rule R16 refuses it, and ESPHome prints the list under the
# refusal), with a code that YAML read as a number.
device_yaml list.yaml "$good"
python3 -B - "$work/list.base.yaml" <<'PY'
import sys
path = sys.argv[1]
text = open(path).read()
head, block = text.split("\nvisonic:\n", 1)
lines = block.splitlines()
items = ["  - " + lines[0].lstrip()] + ["  " + line for line in lines[1:]]
open(path, "w").write(head + "\nvisonic:\n" + "\n".join(items) + "\n")
PY
sed -i '' "s/user_code: $tag h_user_quoted/user_code: $tag h_user_unquoted/" "$work/list.base.yaml"
run_case list refused 'one .visonic:. block only'
# A rule of final validation fails: the block has been validated by then.
device_yaml late-fault.yaml "$good" "visonic:;  mode: observer"
run_case late-fault refused 'mode: observer'
# ---- a value written in the YAML itself (rule R23 refuses it on a device, and must not show it)
device_yaml literal.yaml 'download_code: "8A3F";user_code: "4917"'
run_case literal refused 'must come from the secrets file on a device build'
device_yaml literal-number.yaml 'download_code: 5913;user_code: 4917'
run_case literal-number refused 'must come from the secrets file on a device build'
# ---- host builds carry literals
host_yaml host-quoted.yaml 'download_code: "8A3F";user_code: "4917";panel_id: "7C91E4"'
run_case host-quoted accepted 'user_code: \(hidden\)'
host_yaml host-number.yaml 'download_code: "8A3F";user_code: 4917'
run_case host-number refused 'panel.user_code must be written as text'
host_yaml host-octal.yaml 'download_code: "8A3F";user_code: 0647'
run_case host-octal refused 'panel.user_code must be written as text'
host_yaml host-wrong.yaml 'download_code: "8A3F";user_code: "49x7"'
run_case host-wrong refused 'panel.user_code must be exactly 4 digits'

[ "$fail" -eq 0 ] || { echo "secrets-hidden: FAILED" >&2; exit 1; }
echo "secrets-hidden: $cases configurations (accepted, refused for the secret, refused for something else): no build secret in anything printed or written, in any way of writing it"
