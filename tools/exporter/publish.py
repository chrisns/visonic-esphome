"""Write a set of output files so that a failure leaves nothing half done.

``replace_files`` is used by the vector export and by the dry run of the scrubber. Either every
file of the new set is in place and every old file of the kinds the caller owns is gone, or the
directory is exactly as it was before the call. Nothing in between survives an exception.

How: the new files are written in full into a staging directory beside the target. Only then is
the target touched: the old files move into a backup directory, the new ones move in, and the
backup is deleted. If any step raises, the moves are undone from the backup and the staging
directory is removed.
"""
from __future__ import annotations

import fnmatch
import os
import shutil
from pathlib import Path


def _owned(directory: Path, patterns: tuple[str, ...]) -> list[Path]:
    if not directory.is_dir():
        return []
    return sorted(p for p in directory.iterdir() if p.is_file() and any(fnmatch.fnmatchcase(p.name, pat) for pat in patterns))


def replace_files(out_dir: Path, files: dict[str, str | bytes], owned: tuple[str, ...] = ("*.jsonl",), encoding: str = "ascii") -> None:
    """Make ``out_dir`` hold exactly ``files`` among the names that match ``owned``. All or nothing.

    Files of other names are left alone. Every name in ``files`` must match ``owned`` and be a bare name.
    """
    out_dir = Path(out_dir)
    for name in files:
        if "/" in name or name in (".", "..") or not any(fnmatch.fnmatchcase(name, pat) for pat in owned):
            raise ValueError(f"{name} is not a file name this call may write")
    tag = f"{out_dir.name}.{os.getpid()}"
    staging = out_dir.parent / f".{tag}.staging"
    backup = out_dir.parent / f".{tag}.backup"
    created_dir = not out_dir.exists()
    moved_out: list[Path] = []
    moved_in: list[Path] = []
    try:
        for leftover in (staging, backup):
            if leftover.exists():
                shutil.rmtree(leftover)
        out_dir.parent.mkdir(parents=True, exist_ok=True)
        staging.mkdir()
        for name, content in files.items():
            data = content.encode(encoding) if isinstance(content, str) else content
            (staging / name).write_bytes(data)
        out_dir.mkdir(exist_ok=True)
        backup.mkdir()
        for old in _owned(out_dir, owned):
            os.replace(old, backup / old.name)
            moved_out.append(old)
        for name in files:
            os.replace(staging / name, out_dir / name)
            moved_in.append(out_dir / name)
    except BaseException:
        # Undo: take out what went in, put back what came out. The caller sees the directory as it was.
        for new in moved_in:
            new.unlink(missing_ok=True)
        for old in moved_out:
            os.replace(backup / old.name, old)
        if created_dir and out_dir.is_dir() and not any(out_dir.iterdir()):
            out_dir.rmdir()
        shutil.rmtree(staging, ignore_errors=True)
        shutil.rmtree(backup, ignore_errors=True)
        raise
    shutil.rmtree(staging, ignore_errors=True)
    shutil.rmtree(backup, ignore_errors=True)
