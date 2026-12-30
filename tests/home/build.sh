#!/bin/bash
# Builds for the tests of tests/home. Compile only: nothing is run here.
#   build.sh native   the server on made-up homes, under ASan and UBSan, and the cryptography
#                     as a library. LLVM names the compiler's folder.
#   build.sh host     the real component with the fake panel, by ESPHome (vcore-home-host.yaml)
set -eu
cd "$(dirname "$0")"
here=$(pwd)
repo=$(cd ../.. && pwd)
mkdir -p build/inc/esphome/components
case "${1:-}" in
  native)
    cxx=${LLVM:+$LLVM/}clang++
    cc=${LLVM:+$LLVM/}clang
    ln -sfn "$repo/components/visonic_core" build/inc/esphome/components/visonic_core
    home=$repo/components/visonic_home
    common="-g -O1 -fPIC"
    for c in monocypher monocypher-ed25519; do
      $cc $common -c "$home/$c.c" -o "build/$c.o"
    done
    flags="-std=gnu++20 $common -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Ibuild/inc -I$home"
    core="$repo/components/visonic_core/vc_sha256.cpp $repo/components/visonic_core/vc_aes.cpp"
    # shellcheck disable=SC2086
    $cxx $flags -fsanitize=address,undefined -fno-sanitize-recover=all "$home"/hm_*.cpp $core fake_home.cpp build/*.o -o build/fake_home &
    asan=$!
    # shellcheck disable=SC2086
    $cxx $flags -shared "$home"/hm_*.cpp $core crypto_shim.cpp build/*.o -o build/crypto.so
    wait $asan
    ;;
  host)
    [ -f ../ha6b/build/deps/ArduinoJson/ArduinoJson.h ] || ../ha6b/build_host.sh
    mkdir -p ../esphome/build
    dummy() { sed -n "s/^$1|[a-z_]*|\"\([^\"]*\)\".*/\1/p" ../esphome/dummy_secrets.sh; }
    code=$(dummy vcore_setup_code) password=$(dummy vcore_web_password)
    [ -n "$code" ] && [ -n "$password" ]
    sed -e "s|dummy-setup-code|$code|" -e "s|dummy-page-password|$password|" -e "s|path: ../../components|path: ../../../components|" -e "s|deps: /nonexistent|deps: $repo/tests/ha6b/build/deps|" \
      vcore-home-host.yaml > ../esphome/build/vcore-home-host.yaml
    ../esphome/esphome.sh compile build/vcore-home-host.yaml > "$here/build/compile.log" 2>&1 || {
      grep -E "error|Error" "$here/build/compile.log" | head -40; tail -20 "$here/build/compile.log"; exit 1; }
    ;;
  *) echo "build.sh native|host" >&2; exit 2 ;;
esac
echo "built: tests/home $1"
