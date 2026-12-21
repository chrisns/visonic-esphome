"""Where capture files may be written.

A capture can hold alarm codes and pictures. So the tools refuse to write one inside a git
work tree unless git itself says the path is ignored. Only read-only git commands are used.

Standard library only.
"""

from __future__ import annotations

import os
import subprocess


def _git(args, cwd):
    """Run a read-only git command. Returns (exit code, stdout) or (None, "") if git is missing."""
    try:
        done = subprocess.run(["git"] + list(args), cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                              timeout=10, check=False)
    except (OSError, subprocess.SubprocessError):
        return None, ""
    return done.returncode, done.stdout.decode("utf-8", "replace").strip()


def _existing_parent(path: str) -> str:
    probe = path
    while not os.path.isdir(probe):
        parent = os.path.dirname(probe)
        if parent == probe:
            break
        probe = parent
    return probe


def _has_dot_git(path: str) -> bool:
    probe = path
    while True:
        if os.path.exists(os.path.join(probe, ".git")):
            return True
        parent = os.path.dirname(probe)
        if parent == probe:
            return False
        probe = parent


def check_output_dir(path: str, git=_git):
    """Decide whether capture files may be written in ``path``.

    Returns ``(allowed, reason)``. Allowed means: not inside any git work tree, or inside one
    at a path that git reports as ignored. Anything that cannot be verified is refused.
    """
    target = os.path.realpath(os.path.abspath(os.path.expanduser(path)))
    parent = _existing_parent(target)
    code, top = git(["rev-parse", "--show-toplevel"], parent)
    if code is None:
        if _has_dot_git(parent):
            return False, "this is inside a git work tree and git is not available to check the ignore rules"
        return True, "not in a git work tree"
    if code != 0 or not top:
        if _has_dot_git(parent):
            return False, "this looks like a git work tree but git could not confirm it"
        return True, "not in a git work tree"
    probe = os.path.join(target, "vtap-probe.ignorecheck")
    code, _ = git(["check-ignore", "-q", "--", probe], top)
    if code == 0:
        return True, "git-ignored path inside " + top
    return False, "this is inside the git work tree %s and is not git-ignored" % top


def require_output_dir(path: str) -> str:
    """Create ``path`` if needed and return it, or raise PermissionError with the reason."""
    allowed, reason = check_output_dir(path)
    if not allowed:
        raise PermissionError(
            "refusing to write capture files to %s: %s. Captures can hold codes and pictures. "
            "Point --out at a git-ignored folder (the repo's private/ folder) or outside any repo." % (path, reason))
    target = os.path.abspath(os.path.expanduser(path))
    os.makedirs(target, mode=0o700, exist_ok=True)
    return target
