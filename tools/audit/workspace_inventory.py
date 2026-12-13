#!/usr/bin/env python3
"""Group Git paths by the nearest versioned AGENTS.md. Print JSON or a summary."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
from collections import Counter


CONFLICTS = {"DD", "AU", "UD", "UA", "DU", "AA", "UU"}


def _git(root, *args):
    env = {**os.environ, "GIT_OPTIONAL_LOCKS": "0", "GIT_TERMINAL_PROMPT": "0"}
    result = subprocess.run(["git", "-c", "core.fsmonitor=false", *args],
                            cwd=root, capture_output=True, env=env)
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf-8", "replace").strip() or
                           f"git {args[0]} exited {result.returncode}")
    return result.stdout


def _paths(data):
    if not data:
        return []
    if not data.endswith(b"\0"):
        raise ValueError("incomplete NUL-terminated Git output")
    return data[:-1].decode("utf-8", "surrogateescape").split("\0")


def _charters(paths):
    return {path.rpartition("/")[0] or "." for path in paths
            if path.rpartition("/")[2] == "AGENTS.md"}


def _owner(path, charters):
    directory = path.rpartition("/")[0]
    while directory:
        if directory in charters:
            return directory
        directory = directory.rpartition("/")[0]
    return "."


def _changes(data):
    # Porcelain v1 -z reports the destination before the source of a rename.
    records = iter(_paths(data))
    for record in records:
        if len(record) < 4 or record[2] != " ":
            raise ValueError("invalid Git status record")
        xy, path = record[:2], record[3:]
        change = {"xy": xy, "path": path}
        if "R" in xy or "C" in xy:
            source = next(records, None)
            if not source:
                raise ValueError("missing source of a Git rename/copy")
            change["from"] = source
        yield change


def collect(repo):
    """Read HEAD, index and status; requires an existing checkout with a commit."""
    root = Path(repo).resolve()
    if _git(root, "rev-parse", "--show-prefix") != b"\n":
        raise ValueError("--repo must name the worktree root")
    head = _git(root, "rev-parse", "--verify", "HEAD").decode("ascii").strip()
    original = _paths(_git(root, "ls-tree", "-r", "--name-only", "-z", head))
    indexed = set(_paths(_git(root, "ls-files", "--cached", "-z")))
    old_owners, owners = _charters(original), _charters(indexed)
    modules, roots = {}, {}
    totals = Counter()

    def bucket(table, key):
        return table.setdefault(key, Counter())

    for field, paths, charters in (("head_files", original, old_owners),
                                   ("index_files", indexed, owners)):
        totals[field] = len(paths)
        for path in paths:
            bucket(modules, _owner(path, charters))[field] += 1
            bucket(roots, path.split("/", 1)[0] if "/" in path else ".")[field] += 1

    changes = list(_changes(_git(root, "status", "--porcelain=v1", "-z",
                                 "--untracked-files=all", "--renames",
                                 "--ignore-submodules=none")))
    for change in changes:
        xy, path = change["xy"], change["path"]
        owner = _owner(path, old_owners if xy[0] == "D" else owners)
        change["module"] = owner
        counts = bucket(modules, owner)
        fields = ["changed"]
        if xy == "??":
            fields.append("untracked")
        elif xy in CONFLICTS:
            fields.append("unmerged")
        else:
            if xy[0] != " ":
                fields.append("staged")
            if xy[1] != " ":
                fields.append("unstaged")
        for field in fields:
            counts[field] += 1
            totals[field] += 1
        if "from" in change:
            origin = _owner(change["from"], old_owners if xy[0] in "RC" else owners)
            change["from_module"] = origin
            if origin != owner:
                bucket(modules, origin)["outgoing_rename_or_copy"] += 1
                totals["cross_module_rename_or_copy"] += 1

    return {"schema": 1, "head": head, "counts": dict(totals),
            "index_charters": sorted(owners), "top_level": dict(sorted(roots.items())),
            "modules": dict(sorted(modules.items())), "changes": changes}


def summarize(report):
    counts = report["counts"]
    lines = ["HEAD {} | {} HEAD files, {} index paths, {} versioned charters".format(
        report["head"][:12], counts["head_files"], counts["index_files"],
        len(report["index_charters"])),
        "Paths: {} changed, {} staged, {} unstaged, {} untracked, {} unmerged".format(
            *(counts.get(key, 0) for key in
              ("changed", "staged", "unstaged", "untracked", "unmerged")))]
    for name, module in report["modules"].items():
        if module.get("changed") or module.get("outgoing_rename_or_copy"):
            lines.append("{}: staged {} / unstaged {} / new {} / conflicts {} / outgoing {}".format(
                name, *(module.get(key, 0) for key in
                        ("staged", "unstaged", "untracked", "unmerged", "outgoing_rename_or_copy"))))
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path.cwd())
    parser.add_argument("--json", action="store_true", help="print the complete path inventory")
    args = parser.parse_args()
    print("Reading Git HEAD, index and non-ignored worktree status...", file=sys.stderr, flush=True)
    report = collect(args.repo)
    print(json.dumps(report, ensure_ascii=True, indent=2) if args.json else summarize(report))


if __name__ == "__main__":
    main()
