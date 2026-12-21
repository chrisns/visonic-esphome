"""Test-time access to the reference integration. Never imported by the generator.

The reference is the Python tree at git tag ``esphome-port-oracle-1``. Tests use it to prove
that this tool's own resolver, its pinned facts and the generated tables say what the
reference says. Nothing here may write into that tree: bytecode is off, git is asked not to
touch the index, and ``pyc_files`` lets a caller show that a run left no file behind.

    VISONIC_ORACLE_TREE   the reference tree (default: visonic-pr-uplink beside this repo)
"""

from __future__ import annotations

import ast
import importlib
import importlib.util
import os
import subprocess
import sys
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

TAG = "esphome-port-oracle-1"
TREE = Path(os.environ.get("VISONIC_ORACLE_TREE", Path(__file__).resolve().parents[2].parent / "visonic-pr-uplink")).resolve()
INTEGRATION = TREE / "custom_components" / "visonic"
PANEL_CONFIG = INTEGRATION / "panel_config"
MAPS_IN_TREE = "custom_components/visonic/panel_config/maps"


class ReferenceError_(RuntimeError):
    """The reference tree is missing or is not at the tag."""


def git(*args: str, text: bool = True) -> Any:
    done = subprocess.run(
        ["git", "--no-optional-locks", "-C", str(TREE), *args], capture_output=True, text=text, check=False
    )
    if done.returncode:
        raise ReferenceError_(f"git {' '.join(args)} failed in the reference tree")
    return done.stdout


def guard() -> str:
    """The commit id, when the tree is there, clean and at the tag. Raises otherwise."""
    if not (TREE / ".git").exists():
        raise ReferenceError_(
            f"no reference tree at {TREE}. These tests compare with the reference integration "
            f"at tag {TAG}. Set VISONIC_ORACLE_TREE to where it is."
        )
    head = git("rev-parse", "HEAD").strip()
    if head != git("rev-parse", f"{TAG}^{{commit}}").strip():
        raise ReferenceError_(f"the reference tree is not at the commit that {TAG} names")
    if git("status", "--porcelain").strip():
        raise ReferenceError_("the reference tree has uncommitted or untracked files")
    return head


def pyc_files() -> list[str]:
    """Every bytecode file under the tree, with its change time. Compare before and after."""
    out = []
    for path in sorted(TREE.rglob("*.pyc")):
        if ".git" not in path.parts:
            out.append(f"{path.relative_to(TREE)} {path.stat().st_mtime_ns}")
    return out


def load() -> tuple[Any, Any]:
    """The reference's map loader module and its engine module, without Home Assistant.

    The loader stands alone. The engine uses relative imports, so its directory is mounted
    as a package of its own. The parent package, which needs Home Assistant, is not touched.
    """
    name = "_mapgen_reference_panel_config"
    if name not in sys.modules:
        spec = importlib.util.spec_from_file_location(
            name, PANEL_CONFIG / "__init__.py", submodule_search_locations=[str(PANEL_CONFIG)]
        )
        if spec is None or spec.loader is None:
            raise ReferenceError_(f"cannot load {PANEL_CONFIG}")
        package = importlib.util.module_from_spec(spec)
        sys.modules[name] = package
        spec.loader.exec_module(package)
    return importlib.import_module(f"{name}.settings_map"), importlib.import_module(f"{name}.engine")


def literal(path: Path, name: str) -> Any:
    """The value of a module-level constant, read from the source text and not by import.

    Understands literals and ``frozenset({...})``. For a dict it gives the keys only, because
    the values are objects of the module.
    """
    tree = ast.parse(path.read_text(encoding="utf-8"))
    for node in tree.body:
        if isinstance(node, ast.AnnAssign):
            target, value = node.target, node.value
        elif isinstance(node, ast.Assign) and len(node.targets) == 1:
            target, value = node.targets[0], node.value
        else:
            continue
        if not (isinstance(target, ast.Name) and target.id == name):
            continue
        if isinstance(value, ast.Dict):
            return [key.value for key in value.keys if isinstance(key, ast.Constant)]
        if isinstance(value, ast.Call) and isinstance(value.func, ast.Name) and value.func.id == "frozenset":
            return frozenset(ast.literal_eval(value.args[0]))
        return ast.literal_eval(value)
    raise ReferenceError_(f"{path.name} has no constant called {name}")
