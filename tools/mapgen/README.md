# mapgen: the panel settings table

Packs panel settings maps into const C++ tables. The firmware looks settings up in them
with `components/visonic_core/vc_map.h`. No heap, no parsing at run time, no RAM.

| File | What |
|---|---|
| `mapgen.py` | the generator. Standard library only. Reads `third_party/visonic-maps` and nothing else |
| `resolver.py` | follows a map's `extends` chain and loads the result |
| `facts.py` | the facts that are not in the map files: the gate's constants, the device record rule, the named settings |
| `expect.py` | test time only: what the reference integration says about every row |
| `reference.py` | test time only: access to the reference tree, read-only |
| `tests/` | `test_generator.py` (needs nothing outside the repo), `test_reference.py` (needs the reference tree) |

## Use

```sh
python3 -B tools/mapgen/mapgen.py pmax_8_63 --out-dir DIR              # full, the default
python3 -B tools/mapgen/mapgen.py pmax_8_63 pmax_8_67 --variant lean --out-dir DIR
python3 -B tools/mapgen/mapgen.py --list                               # the 286 names
```

It writes `visonic_map_table.h`, `visonic_map_table.cpp` and `visonic_map_table.size.json`.
A file is rewritten only when its content changed. Variants: `full` has setting labels, menu
paths, option names and device class names. `lean` has none of that text.

Nobody runs it by hand in a build:

- **ESPHome.** `visonic: panel: maps: [...]` and `map_variant:`. The component checks each
  name while the YAML is read, runs the generator in code generation and writes the table
  to the top of the build's `src/`. The size report goes beside `src/`.
- **Native tests.** The Makefile runs the same generator for `NATIVE_MAPS` into
  `tests/native/build/gen/`.

## What it guarantees

- Every file it reads must match `third_party/visonic-maps/SHA256SUMS`. A changed file
  stops the build.
- Before it returns, it unpacks its own tables and compares every setting with the
  resolved map. A difference stops the build.
- The sensitive ranges of each map are a table of their own (`kSensitiveRanges`).
- The gate's constants need no table. They are `constexpr` in the header: the download code
  bytes (`kGateRanges`, `kDownloadCodeAddr`) and the B0 indexes that hold a code
  (`kGateIndexes`). A build with no map still has them.
- The `default` field of a map (factory values, factory codes among them), `source` and
  `title` are never read and are in no table.

## Sizes

Measured 17 Dec 2026 with `make maps-proof` on esp32dev (ESPHome 2026.10.2, ESP-IDF 5.5.6,
compile only), through `tools/size_gate.py`. The slot is 1,835,008 bytes.

| Build | Tables | App image | Flash data | Static RAM |
|---|---|---|---|---|
| no map | 0 linked | 812,576 | 118,604 | 57,084 |
| `pmax_8_63`, full (the default) | 28,169 | 848,800 (46.3%) | 146,828 | 57,084 |
| + `pmax_8_67` (same base) | 28,857 | 849,584 | 147,516 | 57,084 |
| + `pmax_7_150` (another base) | 39,086 | 859,824 | 157,756 | 57,084 |
| `pmax_8_63`, lean | 15,033 | 835,360 | 133,692 | 57,084 |

| Marginal cost | App image | Of which tables |
|---|---|---|
| the default table and the lookup code, against no map | +36,224 | 28,169 (the rest is code) |
| a second map on the same base | +784 | +688 |
| a second map on another base | +11,024 | +10,917 |
| lean in place of full | -13,440 | -13,136 |

Static RAM is the same in every build, and the same as before the table existed (57,084).
The image holds exactly the bytes the generator reported, all in the flash data mapping.
`make maps-proof` fails if any of that stops being true.

## Regenerate

Nothing to do. Every build regenerates. To see the tables: run the command above, or look in
`tests/native/build/gen/full/` after `make test`.

## Add a panel version

1. Find its name: `pmax_<panel type>_<revision>`. The firmware prints it when it meets a
   panel it has no map for (`map_name_text`).
2. Add the name to `panel.maps` in the device YAML. That is all, if the map is in
   `third_party/visonic-maps` (286 are). An unknown name is refused with the nearest names.
3. Only `pmax_8_63` has a B0 index file. Any other version is reached through download
   sessions only, until someone proves its indexes and adds `b0_index_<name>.json` upstream.
4. For a map that is not in the pinned directory: update the pinned copy to a tag that has
   it (`third_party/visonic-maps/README.md`), then `make check`.

## Tests

```sh
make mapgen-test    # test_generator.py, then test_reference.py
make test           # the lookup against the reference, row by row (tests/native/test_map.cpp)
```

`expect.py` also asks the reference about options given by their names: the exact text of
an option, other letter case and spacing, the text without its menu number, and names
that are none. The lookup `map_option_by_label` must agree on every one of them. A line of
that kind is marked `by_name`, because a build made with the lean variant holds no names
and must refuse what the full variant takes.

`make test` needs the reference tree only for that row-by-row check. Without the tree it
skips that one test, says so in one line, and runs everything else. `make mapgen-test`
and `make check` need the tree.

`test_reference.py` proves, over all 286 maps (885,082 settings): the pinned files are the
files at the tag, `resolver.py` gives what the reference loader gives, and `facts.py` holds
what the reference holds, including both of its index lists. It fails when the reference
tree is missing. Nothing in a build imports that tree.
