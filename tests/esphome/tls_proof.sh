#!/bin/bash
# fixc (review 2, M4): how the esp32 full build handles the cloud's certificate. Run after
# `make integ-esp32`, which compiles vcore-esp32-full.yaml (cloud.tls_verify: none).
#   1. cloud.tls_verify reaches the HTTPS worker: the generated main.cpp calls set_cloud_tls.
#   2. "none" is kept to the cloud's own connection: the certificate bundle option, whose
#      attach hook the worker uses to skip the check there, is on.
#   3. Nothing turns certificate checks off for the whole image: CONFIG_ESP_TLS_INSECURE and
#      CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY are off in the built sdkconfig.
# Compile only. Nothing is uploaded or run.
set -u
cd "$(dirname "$0")"
node=vcore-esp32-full
dir=.esphome/build/$node
sdk=$dir/sdkconfig.$node
main=$dir/src/main.cpp
fail=0
[ -f "$sdk" ] && [ -f "$main" ] || { echo "tls-proof: no build of $node (run make integ-esp32 first)" >&2; exit 1; }
if grep -q -E 'set_cloud_tls\(nullptr\)' "$main"; then echo "  main.cpp: set_cloud_tls(nullptr) (tls_verify: none)"; else echo "tls-proof: FAIL: main.cpp does not hand cloud.tls_verify to the worker" >&2; fail=1; fi
if grep -q -x 'CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y' "$sdk"; then echo "  sdkconfig: CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y"; else echo "tls-proof: FAIL: the certificate bundle option is off, so tls_verify: none cannot connect" >&2; fail=1; fi
for option in CONFIG_ESP_TLS_INSECURE CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY; do
  if grep -q -x "$option=y" "$sdk"; then echo "tls-proof: FAIL: $option is on: certificate checks are off for the whole image" >&2; fail=1; else echo "  sdkconfig: $option off"; fi
done
# The positive control of the last check: the pattern finds an option that is on.
grep -q -x 'CONFIG_ESP_TLS_USING_MBEDTLS=y' "$sdk" || { echo "tls-proof: FAIL: the sdkconfig search finds nothing it should" >&2; fail=1; }
[ $fail -eq 0 ] && echo "tls-proof: cloud.tls_verify is per connection; no image-wide certificate skip"
exit $fail
