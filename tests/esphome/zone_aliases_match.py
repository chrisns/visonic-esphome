#!/usr/bin/env python3
"""The per-device setting aliases are written once, in tools/mapgen/facts.py ZONE_ALIASES.
Two things read that list: the table generator, which makes the firmware's alias enum and
table (visonic_map::ZoneAlias, used by components/visonic_core/vc_zone_params.cpp), and
ZONE_SETTINGS in components/visonic/ha_codegen.py (what the YAML accepts).

This guard keeps it that way. Exit 1 when:
  * the generated table differs from facts.ZONE_ALIASES (alias, order, kind, candidates);
  * ha_codegen.py's ZONE_SETTINGS is not built from facts.ZONE_ALIASES, or gives other
    aliases, kinds or order;
  * an alias name is written as a string literal in ha_codegen.py or vc_zone_params.*
    (a second copy of the list);
  * docs/sensor-settings.md or the site's configuration reference leaves an alias out, or
    gives another per-entity RAM figure than ha_codegen.py's measured RAM_EACH["config"].
"""

from __future__ import annotations

import ast
import importlib.util
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def generated_aliases(mapgen) -> list[tuple[str, bool, tuple[str, ...]]]:
    header = mapgen.build([])["header"]
    table = header[header.index("kZoneAliases[kZoneAliasCount] = {") :]
    table = table[: table.index("\n};")]
    out = []
    for m in re.finditer(r'\{"([a-z_0-9]+)", (true|false), \{([^}]*)\}\}', table):
        names = tuple(n.strip().removeprefix("Named::") for n in m.group(3).split(","))
        out.append((m.group(1), m.group(2) == "true", tuple(n for n in names if n != "kNotNamed")))
    return out


def schema_aliases(facts) -> list[tuple[str, bool]]:
    tree = ast.parse((ROOT / "components/visonic/ha_codegen.py").read_text())
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "ZONE_SETTINGS" for t in node.targets):
            source = ast.unparse(node.value)
            if "_facts().ZONE_ALIASES" not in source or isinstance(node.value, ast.Dict):
                raise SystemExit(f"zone_aliases_match: ZONE_SETTINGS must be built from facts.ZONE_ALIASES, not {source}")
            value = eval(compile(ast.Expression(node.value), "ha_codegen.py", "eval"), {"_facts": lambda: facts})
            return [(alias, bool(kind)) for alias, (_label, kind) in value.items()]
    raise SystemExit("zone_aliases_match: ZONE_SETTINGS not found in ha_codegen.py")


def second_copies(aliases: list[str]) -> list[str]:
    found = []
    for rel in (
        "components/visonic/ha_codegen.py",
        "components/visonic_core/vc_zone_params.cpp",
        "components/visonic_core/vc_zone_params.h",
    ):
        text = (ROOT / rel).read_text()
        found += [f"{rel}: {a}" for a in aliases if f'"{a}"' in text]
    return found


DOCS = ("docs/sensor-settings.md", "site/content/configuration.md")


def ram_each_config() -> int:
    tree = ast.parse((ROOT / "components/visonic/ha_codegen.py").read_text())
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "RAM_EACH" for t in node.targets):
            return int(ast.literal_eval(node.value)["config"])
    raise SystemExit("zone_aliases_match: RAM_EACH not found in ha_codegen.py")


def doc_problems(aliases: list[str]) -> list[str]:
    ram = ram_each_config()
    out = []
    for rel in DOCS:
        text = (ROOT / rel).read_text()
        out += [f"{rel} does not list `{a}`" for a in aliases if f"`{a}`" not in text]
        if f"{ram} bytes of static RAM" not in text:
            out.append(f"{rel} does not give the measured {ram} bytes of static RAM per zone entity")
    return out


def main() -> int:
    mapgen = _load("visonic_mapgen", ROOT / "tools/mapgen/mapgen.py")
    facts = mapgen.facts
    want = [(alias, bool(kind), tuple(names)) for alias, _label, kind, names in facts.ZONE_ALIASES]
    problems = []
    gen = generated_aliases(mapgen)
    if not want or gen != want:
        problems.append(f"the generated table has {gen}\n  and facts.ZONE_ALIASES has {want}")
    schema = schema_aliases(facts)
    if schema != [(a, k) for a, k, _ in want]:
        problems.append(f"the YAML schema has {schema}\n  and facts.ZONE_ALIASES has {want}")
    copies = second_copies([a for a, _, _ in want])
    if copies:
        problems.append("alias names written out a second time: " + ", ".join(copies))
    problems += doc_problems([a for a, _, _ in want])
    if problems:
        for p in problems:
            print(f"zone_aliases_match: {p}", file=sys.stderr)
        return 1
    print(f"zone aliases: {len(want)}, written once in facts.py; the generated table and the YAML schema match it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
