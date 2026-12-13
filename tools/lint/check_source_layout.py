#!/usr/bin/env python3
"""Enforce repository ownership without relying on local ignored files."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile
ROOT = Path(__file__).resolve().parents[2]


def git(root, *args):
    p = subprocess.run(["git", *args], cwd=root, capture_output=True)
    if p.returncode:
        raise RuntimeError(p.stderr.decode("utf-8", errors="replace"))
    return p.stdout


def paths(root, *args):
    return {name for name in git(root, *args).decode("utf-8", "surrogateescape").split("\0") if name}


def valid_wrapper(contents):
    return (len(contents.splitlines()) <= 15 and b"exec(compile(" in contents
            and b'"tools/' in contents)


def violations(root):
    contract = json.loads((root / "contracts/source-layout.json").read_text(encoding="utf-8"))
    tracked = paths(root, "ls-files", "--cached", "-z")
    if not tracked:
        raise RuntimeError("refusing an empty inventory")
    forbidden = contract["scratch_roots"] + contract["private_implementation_roots"] + contract["protected_original_copies"]
    failures = []
    for p in sorted(tracked):
        if any(p.startswith(s) if s.endswith("/") else p == s for s in forbidden):
            failures.append("local/private/upstream content tracked: " + p)
        if p.startswith("contracts/") and re.search(r"(?:plan|verification|audit|migration|limits)-20\d\d-", Path(p).name):
            failures.append("dated delivery record belongs under local docs/: " + p)
    # The staged wrapper is what would ship. Inspect it even when the worktree
    # version was deleted or fixed after staging. New/modified live wrappers
    # get the same gate before staging. Other untracked files remain private.
    manual = contract["manual_entrypoints"]
    unmerged = paths(root, "diff", "--name-only", "--diff-filter=U", "-z", "--", manual)
    for p in sorted(p for p in tracked if p.startswith(manual) and p.endswith(".py")):
        if p in unmerged:
            failures.append("unmerged manual entrypoint: " + p)
        elif not valid_wrapper(git(root, "show", ":" + p)):
            failures.append("staged manual Python entrypoint contains backend logic: " + p)
    live = paths(root, "ls-files", "--cached", "--others", "--exclude-standard", "-z", "--", manual)
    deleted = paths(root, "ls-files", "--deleted", "-z", "--", manual)
    for p in sorted(p for p in live - deleted - unmerged if p.endswith(".py")):
        source = root / p
        if source.is_symlink() or not valid_wrapper(source.read_bytes()):
            failures.append("worktree manual Python entrypoint contains backend logic: " + p)
    return failures


def self_check():
    with tempfile.TemporaryDirectory(prefix="jce-layout-") as tmp:
        root = Path(tmp)
        git(root, "init", "-q")
        git(root, "config", "core.excludesFile", str(root / "no-global-ignore"))
        (root / "contracts").mkdir()
        (root / "contracts/source-layout.json").write_bytes((ROOT / "contracts/source-layout.json").read_bytes())
        git(root, "add", "contracts/source-layout.json")
        assert not violations(root)
        # Ordinary public implementation directories have no special ban.
        for path in ("engine/src/middleware/ai_dispatch/provider.c",
                     "tests/middleware/ai_dispatch/probe.c",
                     "tools/ai/operation.py", "tools/automation/workflow.py"):
            q = root / path
            q.parent.mkdir(parents=True, exist_ok=True)
            q.write_text("sample\n", encoding="utf-8")
            git(root, "add", path)
            assert not violations(root), path
        # Legacy private content is local scratch, not a publishable source
        # tree. Move only reviewed work into ordinary public directories.
        for path in ("docs/local.md", "private/algorithm.py",
                     "engine/src/renderer/internal/stb_image.h",
                     "contracts/media-verification-2026-09-29.md", "scripts/bad.py"):
            q = root / path
            q.parent.mkdir(parents=True, exist_ok=True)
            q.write_text("sample\n", encoding="utf-8")
            git(root, "add", path)
            assert violations(root), path
            git(root, "rm", "--cached", "--", path)
            q.unlink()
        assert not violations(root)
        wrapper = root / "scripts/probe.py"
        wrapper.write_bytes(b"backend()\n")
        assert violations(root), "untracked backend"
        git(root, "add", "--", "scripts/probe.py")
        wrapper.write_bytes(b'exec(compile("tools/probe.py"))\n')
        assert any("staged" in item for item in violations(root)), "bad staged, good worktree"
        git(root, "add", "--", "scripts/probe.py")
        wrapper.write_bytes(b"backend()\n")
        assert any("worktree" in item for item in violations(root)), "good staged, bad worktree"
        wrapper.unlink()
        assert not violations(root), "staged wrapper deleted in the worktree"
    print("source-layout self-check: PASS (4 public roots, 5 negative controls); staged/worktree controls: PASS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-check", action="store_true")
    args = parser.parse_args()
    if args.self_check:
        self_check()
        return 0
    errors = violations(ROOT)
    for error in errors:
        print("FAIL:", error)
    print("source-layout:", "FAIL" if errors else "PASS")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
