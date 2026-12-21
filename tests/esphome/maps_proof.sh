#!/bin/bash
# THE SETTINGS TABLE FOLLOWS THE YAML, on host and on esp32dev.
#
# Claims under test:
#   1. `panel.maps` and `panel.map_variant` decide the table that is generated, compiled
#      and linked. Changing the list in a build directory that already exists gives the
#      new table, not a stale one.
#   2. The host program runs the lookup self-test at boot on the table it was linked with,
#      and that table is the one code generation reported.
#   3. On esp32dev every table reaches the firmware image, costs read-only flash only and
#      not one byte of static RAM. The cost of a first map, of a second map on the same
#      base and of one on another base is measured through tools/size_gate.py.
#
# One YAML per platform is written for each case (vcore-host-maps.yaml and
# vcore-esp32-maps.yaml, not committed), always under the same node name, so each case
# after the first is an incremental build. Compile only for esp32. The host program runs
# inside net_fence, has no socket to open that is not loopback, and is stopped by its pid.
#
#   maps_proof.sh          both platforms
#   maps_proof.sh host     the host cases only
#   maps_proof.sh esp32    the esp32dev cases only
set -u
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
only="${1:-all}"
xtensa_nm=${XTENSA_BIN:-$(ls -d "$("$(dirname "$0")"/../../tools/idf_dir.sh)"/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin 2>/dev/null | tail -1)}/xtensa-esp32-elf-nm
mkdir -p build
fail=0
bad() {
  echo "maps-proof: FAIL: $*" >&2
  fail=1
}

# write_yaml <file> <base yaml> <node> <maps as a YAML list> <variant>
write_yaml() {
  cat > "$1" <<EOF
# Written by maps_proof.sh for one case. Not committed.
packages:
  base: !include $2

esphome:
  name: $3

visonic:
  build_layout_probe: false
  panel:
    maps: $4
    map_variant: $5
EOF
}

# report <node> <key>: a value from the generator's size report of that build.
report() {
  python3 -B -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' ".esphome/build/$1/visonic_map_table.size.json" "$2"
}

# ---------------------------------------------------------------------------- host

host_node=vcore-host-maps
host_program=.esphome/build/$host_node/.pioenvs/$host_node/program

# host_case <label> <maps> <variant>: build, run, and leave the log in build/maps-host-<label>.log
host_case() {
  local label="$1" log="build/maps-host-$1.log"
  write_yaml vcore-host-maps.yaml vcore-host.yaml "$host_node" "$2" "$3"
  if ! ./esphome.sh compile vcore-host-maps.yaml > "build/maps-host-$label.build.log" 2>&1; then
    bad "the host build with maps $2 ($3) does not compile, see tests/esphome/build/maps-host-$label.build.log"
    return 1
  fi
  rm -rf build/prefs-maps
  mkdir -p build/prefs-maps
  env ESPHOME_PREFDIR="$PWD/build/prefs-maps" DYLD_INSERT_LIBRARIES="$PWD/build/net_fence.dylib" "$host_program" > "$log.raw" 2>&1 &
  local pid=$!
  for _ in $(seq 40); do
    grep -q "boot self-test:" "$log.raw" 2>/dev/null && break
    kill -0 "$pid" 2>/dev/null || break
    perl -e 'select(undef, undef, undef, 0.25)'
  done
  kill "$pid" 2>/dev/null
  wait "$pid" 2>/dev/null
  sed $'s/\x1b\\[[0-9;]*m//g' "$log.raw" > "$log"
  rm -f "$log.raw"
  grep -q "net_fence: active" "$log" || bad "the host program ran without net_fence ($log)"
  grep -q "net_fence: refused" "$log" && bad "the host program tried to reach outside loopback ($log)"
  # The table that runs is the table code generation reported.
  local want got
  want=$(report "$host_node" table_id | tr 'A-F' 'a-f' | sed 's/^0x//')
  got=$(sed -n 's/.*map self-test: PASS .* table=\([0-9a-f]*\) .*/\1/p' "$log" | head -1)
  if [ -z "$got" ]; then
    bad "$label: the map self-test did not pass at boot ($log)"
    grep -h "map self-test" "$log" >&2
    return 1
  fi
  [ "$want" = "$got" ] || bad "$label: the program holds table $got, code generation reported $want"
  grep -h "map self-test:\|map [0-9]*: " "$log" | sed 's/^\[[0-9:]*\]\[I\]\[visonic:[0-9]*\]: /    /'
  host_id=$got
}

host_has() { grep -q "$2" "build/maps-host-$1.log" || bad "$1: the boot log does not say: $2"; }
host_has_not() { grep -q "$2" "build/maps-host-$1.log" && bad "$1: the boot log says, and must not: $2"; }

if [ "$only" = all ] || [ "$only" = host ]; then
  /usr/bin/clang -dynamiclib -O1 -o build/net_fence.dylib net_fence.c || exit 2
  echo "== host: two maps on the same base"
  host_id=
  host_case same "[pmax_8_63, pmax_8_67]" full
  id_same=$host_id
  host_has same "map self-test: PASS maps=2 settings=8395 "
  host_has same "map 0: pmax_8_63, 4200 settings"
  host_has same "map 1: pmax_8_67, 4195 settings"
  host_has same "maps=pmax_8_63+pmax_8_67 map_variant=full"

  echo "== host: the list changed in the same build directory (the second map is on another base)"
  host_id=
  host_case other "[pmax_8_63, pmax_7_150]" full
  id_other=$host_id
  host_has other "map self-test: PASS maps=2 "
  host_has other "map 1: pmax_7_150, "
  host_has_not other "pmax_8_67"
  [ -n "$id_same" ] && [ "$id_same" != "$id_other" ] || bad "the table did not change when the map list did ($id_same, $id_other)"

  echo "== host: no map at all"
  host_id=
  host_case none "[]" full
  host_has none "map self-test: PASS maps=0 settings=0 "
  host_has none "maps=none map_variant=full"
  host_has none "a panel of type 255 revision 255 gives no-map"
  host_has_not none "map 0: "

  echo "== host: the default map without display text"
  host_id=
  host_case lean "[pmax_8_63]" lean
  host_has lean "map self-test: PASS maps=1 settings=4200 .* text=0"
  host_has lean "map_variant=lean"
  # The default build (vcore-host.yaml, built by make host-build) is the full form of the same list.
  if [ -f .esphome/build/vcore-host/visonic_map_table.size.json ]; then
    full_bytes=$(report vcore-host rodata_bytes)
    lean_bytes=$(report "$host_node" rodata_bytes)
    echo "    default list: $full_bytes bytes of tables with display text, $lean_bytes without"
    [ "$lean_bytes" -lt "$full_bytes" ] || bad "the lean table is not smaller than the full one"
  fi
  rm -rf build/prefs-maps
fi

# ---------------------------------------------------------------------------- esp32dev

esp_node=vcore-esp32-maps
esp_dir=.esphome/build/$esp_node
elf=$esp_dir/build/firmware.elf
gate() { python3 "$root/tools/size_gate.py" "$esp_dir" "$@"; }

# The generated tables as the linker placed them. Prints two numbers: the bytes of the
# tables that are in the image (by the names in the generator's report), and how many of
# them lie outside the flash data mapping of the ESP32 (0x3F400000 to 0x3F800000), which
# must be none: a table in RAM would cost static RAM.
linked_tables() {
  "$xtensa_nm" -S -C "$elf" 2>/dev/null | python3 -B -c 'import json, sys
names = {"visonic_map::" + name for name in json.load(open(sys.argv[1]))["tables"]}
kept = outside = 0
for line in sys.stdin:
    part = line.split()
    if len(part) == 4 and part[3] in names:
        kept += int(part[1], 16)
        outside += 0 if 0x3F400000 <= int(part[0], 16) < 0x3F800000 else 1
print(kept, outside)' "$esp_dir/visonic_map_table.size.json"
}

# esp_case <label> <maps> <variant> <title>
esp_case() {
  local label="$1"
  write_yaml vcore-esp32-maps.yaml vcore-esp32.yaml "$esp_node" "$2" "$3"
  if ! ./esphome.sh compile vcore-esp32-maps.yaml > "build/maps-esp32-$label.build.log" 2>&1; then
    bad "the esp32dev build with maps $2 ($3) does not compile, see tests/esphome/build/maps-esp32-$label.build.log"
    return 1
  fi
  cp "$esp_dir/visonic_map_table.size.json" "build/map-table-$label.json"
  local want kept outside
  want=$(report "$esp_node" rodata_bytes)
  read -r kept outside < <(linked_tables)
  echo "    $4: the generator made $want bytes of tables, the firmware image holds $kept"
  if [ "$label" = none ]; then
    # With no map nothing refers to the empty tables and the linker drops them.
    [ "$kept" -le "$want" ] || bad "$label: the image holds $kept bytes of tables with no map in the build"
  elif [ "$kept" != "$want" ]; then
    # Everything is linked: the self-test in the hub reaches every table.
    bad "$label: the image holds $kept bytes of tables, the generator made $want"
  fi
  [ "$outside" = 0 ] || bad "$label: $outside settings table(s) lie outside the flash data mapping"
  "$xtensa_nm" -C "$elf" | grep -q ' vcore::map_self_test(bool)$' || bad "$label: the lookup self-test is not in the image"
  if [ "$label" = none ]; then
    gate --label "$4" --save build/map-size-none.json > "build/map-size-$label.txt" || bad "$label: over a size limit"
  else
    gate --label "$4" --save "build/map-size-$label.json" --against build/map-size-none.json --max-static-growth 0 \
      > "build/map-size-$label.txt" || bad "$label: static RAM grew with the table, or a size limit was passed"
  fi
  sed -n '2,3p;5p' "build/map-size-$label.txt" | sed 's/^/    /'
}

if [ "$only" = all ] || [ "$only" = esp32 ]; then
  echo "== esp32dev (compile only): the cost of the table"
  esp_case none "[]" full "no map" &&
    esp_case default "[pmax_8_63]" full "pmax_8_63 (the default)" &&
    esp_case same "[pmax_8_63, pmax_8_67]" full "pmax_8_63 + pmax_8_67 (same base)" &&
    esp_case other "[pmax_8_63, pmax_7_150]" full "pmax_8_63 + pmax_7_150 (another base)" &&
    esp_case lean "[pmax_8_63]" lean "pmax_8_63, lean" &&
    python3 -B - <<'EOF' || fail=1
import json
rows = [("none", "no map"), ("default", "pmax_8_63, full (the default)"), ("same", "+ pmax_8_67, same base"),
        ("other", "+ pmax_7_150, another base"), ("lean", "pmax_8_63, lean")]
size = {k: json.load(open(f"build/map-size-{k}.json")) for k, _ in rows}
table = {k: json.load(open(f"build/map-table-{k}.json")) for k, _ in rows}
print("    %-32s %9s %10s %10s %10s   %s" % ("case", "tables", "app image", "flash data", "static RAM", "against"))
for key, title in rows:
    base = "none" if key in ("default", "lean") else "default" if key in ("same", "other") else None
    note = ""
    if base:
        d = {f: size[key][f] - size[base][f] for f in ("image_bytes", "flash_data_bytes", "static_ram_bytes")}
        note = "%s: image %+d, flash data %+d, static RAM %+d, tables %+d" % (
            "no map" if base == "none" else "the default", d["image_bytes"], d["flash_data_bytes"], d["static_ram_bytes"],
            table[key]["rodata_bytes"] - table[base]["rodata_bytes"])
    print("    %-32s %9d %10d %10d %10d   %s" % (title, table[key]["rodata_bytes"], size[key]["image_bytes"],
                                                size[key]["flash_data_bytes"], size[key]["static_ram_bytes"], note))
ram = {size[k]["static_ram_bytes"] for k, _ in rows}
if len(ram) != 1:
    raise SystemExit("maps-proof: FAIL: static RAM differs between map lists: %s" % sorted(ram))
grow = size["default"]["flash_data_bytes"] - size["none"]["flash_data_bytes"]
want = table["default"]["rodata_bytes"] - table["none"]["rodata_bytes"]
if not want - 96 <= grow <= want + 1024:
    raise SystemExit("maps-proof: FAIL: the default table adds %d bytes of flash data, the generator made %d" % (grow, want))
print("    static RAM is the same in all five builds: %d bytes" % ram.pop())
EOF
fi

rm -f vcore-host-maps.yaml vcore-esp32-maps.yaml
[ "$fail" -eq 0 ] || exit 1
echo "maps-proof: the table follows the YAML on both platforms, and costs flash only"
