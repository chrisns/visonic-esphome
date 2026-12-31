#!/bin/bash
# dummy_secrets.sh <directory>: write the dummy secrets file of the ESPHome tests and one
# fragment per secret into <directory>. Every value here is made up: the fixture codes of
# docs/design/INDEX.md section 12, and values that are wrong on purpose (among them the
# placeholders of examples/secrets.example.yaml, which the build must refuse). The files are
# written to a scratch name first and moved into place, so that two builds that start at
# the same moment both find whole files.
set -eu
out="$1"
mkdir -p "$out"
tmp=$(mktemp -d "$out/.new.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
# name | the option it stands for | the value, written as the secrets file has it
entries='vcore_download_code|download_code|"5678"
vcore_user_code|user_code|"1234"
vcore_panel_id|panel_id|"1A2B3C"
vcore_capture_token|token|"dummy-capture-token-0123456789"
vcore_encryption_key|encryption_key|"000102030405060708090a0b0c0d0e0f"
vcore_token_short|token|"too-short"
vcore_user_code_not_digits|user_code|"12A4"
vcore_download_code_short|download_code|"567"
vcore_panel_id_short|panel_id|"1A2B3"
vcore_user_code_unquoted|user_code|1234
vcore_token_placeholder|token|"replace-with-a-long-random-token"
vcore_download_code_placeholder|download_code|"XXXX"
vcore_user_code_placeholder|user_code|"XXXX"
vcore_download_code_zero|download_code|"0000"
vcore_panel_id_zero|panel_id|"000000"
vcore_encryption_key_zero|encryption_key|"00000000000000000000000000000000"
vcore_setup_code|setup_code|"031-45-154"
vcore_setup_code_easy|setup_code|"123-45-678"
vcore_setup_code_placeholder|setup_code|"XXX-XX-XXX"
vcore_web_password|password|"correct horse battery"
vcore_web_password_short|password|"too short"
vcore_web_password_placeholder|password|"replace-with-a-long-password"'
{
  echo "# Dummy values for the ESPHome tests. Written by tests/esphome/dummy_secrets.sh. Nothing real."
  printf '%s\n' "$entries" | while IFS='|' read -r name _option value; do echo "$name: $value"; done
} > "$tmp/secrets.yaml"
printf '%s\n' "$entries" | while IFS='|' read -r name option _value; do
  printf '%s: !secret %s\n' "$option" "$name" > "$tmp/$name.yaml"
done
cat "$tmp/vcore_download_code.yaml" "$tmp/vcore_user_code.yaml" > "$tmp/codes.yaml"
cat "$tmp/codes.yaml" "$tmp/vcore_panel_id.yaml" > "$tmp/panel.yaml"
for file in "$tmp"/*.yaml; do
  cmp -s "$file" "$out/$(basename "$file")" 2>/dev/null || mv -f "$file" "$out/$(basename "$file")"
done
