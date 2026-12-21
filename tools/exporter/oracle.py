"""Access to the Python reference tree, read-only.

The reference is the tree at git tag ``esphome-port-oracle-1``. Nothing here may write into it:
no bytecode, no pytest cache, no generated file. ``guard()`` refuses a tree that is dirty or not at
the tag, and ``fingerprint()`` lets a caller prove that a run changed no file in it.

Environment overrides:
    VISONIC_ORACLE_TREE     the reference tree (default: visonic-pr-uplink beside this repo)
    VISONIC_ORACLE_PYTHON   an interpreter that has pytest, pytest-asyncio and cryptography (no default;
                            make inst-exporter sets it to HA6_PY)
"""
from __future__ import annotations

import hashlib
import importlib
import importlib.util
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
# test_codec can be pointed at a real capture file through this variable. Never here.
os.environ.pop("PL31_CAPTURE", None)

TAG = "esphome-port-oracle-1"
TREE = Path(os.environ.get("VISONIC_ORACLE_TREE", Path(__file__).resolve().parents[2].parent / "visonic-pr-uplink")).resolve()
REPO = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
VECTORS = REPO / "tests" / "vectors"
PRIVATE = REPO / "private"

_NEEDED = ("pytest", "pytest_asyncio", "cryptography")


class OracleError(RuntimeError):
    """The reference tree is not usable as it stands."""


def _has_modules() -> bool:
    return all(importlib.util.find_spec(name) is not None for name in _NEEDED)


def ensure_interpreter() -> None:
    """Re-run this script under an interpreter that can run the reference tests, if needed."""
    if _has_modules():
        return
    if os.environ.get("VISONIC_EXPORTER_REEXEC"):
        raise OracleError("the chosen interpreter lacks pytest, pytest-asyncio or cryptography")
    named = os.environ.get("VISONIC_ORACLE_PYTHON", "")
    if not named:
        raise OracleError(f"{sys.executable} lacks pytest, pytest-asyncio or cryptography, and VISONIC_ORACLE_PYTHON "
                          "is not set: point it at an interpreter that has all three (make inst-exporter passes HA6_PY)")
    candidate = shutil.which(named)
    if candidate is None:
        raise OracleError(f"VISONIC_ORACLE_PYTHON={named} is not an interpreter that can be run")
    env = dict(os.environ, VISONIC_EXPORTER_REEXEC="1", PYTHONDONTWRITEBYTECODE="1")
    os.execve(candidate, [candidate, "-B", *sys.argv], env)


def _git(*args: str) -> str:
    # --no-optional-locks: even a status query must not rewrite the index of the reference tree.
    done = subprocess.run(
        ["git", "--no-optional-locks", "-C", str(TREE), *args], capture_output=True, text=True, check=False
    )
    if done.returncode:
        raise OracleError(f"git {' '.join(args)} failed in the reference tree")
    return done.stdout


def guard() -> str:
    """Return the commit id when the tree is clean and HEAD is the tagged commit. Raise otherwise."""
    if not (TREE / ".git").exists():
        raise OracleError(f"no reference tree at {TREE}")
    head = _git("rev-parse", "HEAD").strip()
    tagged = _git("rev-parse", f"{TAG}^{{commit}}").strip()
    if head != tagged:
        raise OracleError(f"reference HEAD is not the commit that {TAG} points at")
    if _git("status", "--porcelain").strip():
        raise OracleError("reference tree has uncommitted or untracked files")
    return head


def fingerprint() -> str:
    """A digest of every path, size and modification time in the tree (git internals left out)."""
    digest = hashlib.sha256()
    for root, dirs, files in os.walk(TREE):
        dirs[:] = sorted(d for d in dirs if d != ".git")
        for name in sorted(files):
            path = Path(root) / name
            stat = path.stat()
            digest.update(f"{path.relative_to(TREE)}\0{stat.st_size}\0{stat.st_mtime_ns}\n".encode())
        digest.update(f"{Path(root).relative_to(TREE)}/\n".encode())
    return digest.hexdigest()


_loaded: dict[str, object] = {}


def _register_panel_config() -> None:
    """Make ``panel_config`` importable without its parent package (which imports Home Assistant)."""
    if "panel_config" in sys.modules:
        return
    pkg_dir = TREE / "custom_components" / "visonic" / "panel_config"
    spec = importlib.util.spec_from_file_location(
        "panel_config", pkg_dir / "__init__.py", submodule_search_locations=[str(pkg_dir)]
    )
    module = importlib.util.module_from_spec(spec)
    sys.modules["panel_config"] = module
    spec.loader.exec_module(module)


def setup_imports() -> None:
    """Put the two reference packages on the import path the way their own tests do."""
    direct = str(TREE / "custom_components" / "visonic" / "direct")
    if direct not in sys.path:
        sys.path.insert(0, direct)
    _register_panel_config()


def mod(name: str):
    """Import a reference module by its test-side name, for example ``pl31.codec``."""
    if name not in _loaded:
        setup_imports()
        _loaded[name] = importlib.import_module(name)
    return _loaded[name]


MAP_DIR = TREE / "custom_components" / "visonic" / "panel_config" / "maps"
PM30 = (8, 63)  # panel type and revision of the PowerMaster-30 map used for samples


def interpreter() -> str:
    return sys.executable
