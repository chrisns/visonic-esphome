# Panel settings maps (pinned copy)

The inputs of `tools/mapgen`. A build reads the maps from here and from nowhere else, so it
needs nothing outside this repo.

| | |
|---|---|
| What | `maps/`: 286 per-version files (`pmax_<type>_<revision>.json`), 23 gzip base files (`base_*.json.gz`) and the one B0 index file (`b0_index_pmax_8_63.json`). 310 files |
| What they are | panel memory layout facts, derived for interoperability from PowerManage template data by the author's own tool. Not part of the upstream visonic integration |
| Published in | the author's fork [chrisns/visonic](https://github.com/chrisns/visonic/tree/pr/visonic-all), `custom_components/visonic/panel_config/maps/` |
| Tag | `esphome-port-oracle-1` |
| Commit | `0990cb04698457910882c2b60d6f6e0ea6bc4890` |
| Checksums | `SHA256SUMS`, one line per file in `maps/` |

The files are byte for byte what that commit holds. Nothing was edited, renamed or left out.

## Check

```sh
cd third_party/visonic-maps/maps && shasum -a 256 -c ../SHA256SUMS
```

`tools/mapgen/tests/test_reference.py` also compares every file with the tag, when the
reference tree is on this machine.

## How the copy was made

```sh
REF="$VISONIC_ORACLE_TREE"  # a clone of chrisns/visonic with the tag at the commit above
git --no-optional-locks -C "$REF" archive --format=tar esphome-port-oracle-1 \
    custom_components/visonic/panel_config/maps \
  | tar -x -C third_party/visonic-maps --strip-components 3
(cd third_party/visonic-maps/maps && shasum -a 256 *) > third_party/visonic-maps/SHA256SUMS
```

`git archive` reads the tag, not the working tree, and writes nothing into the reference
repo. To move to another tag: delete `maps/`, run the two commands with the new tag,
update this table, then run `make check`.

## What a reader should know

- A per-version file is either a full map or an overlay (`extends`) on another file here.
  `tools/mapgen/resolver.py` follows the chain.
- The `default` field of a setting holds factory values. For code settings those are factory
  code digits. The generator never reads `default`, `source` or `title`, and no generated
  table contains them.
- Only one version has a B0 index file. Every other version works through download
  sessions only.
