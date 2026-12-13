#!/usr/bin/env python3
"""Synchronize only the Java ABI and README version spans from root CMake.

Staged synchronization reads each mirror from the index and worktree separately.
It never adds the whole working file, so unrelated unstaged edits stay unstaged.
The independent commit-message validator remains the release-subject authority.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile

# A read-only check must not create an import cache in the checkout.
sys.dont_write_bytecode = True
from check_release_version import JAVA, README, VERSION, check_files, version


ROOT = Path(__file__).resolve().parents[2]
CMAKE_PATH = "CMakeLists.txt"
JAVA_PATH = "engine/java/com/jce/JceRuntime.java"
README_PATH = "README.md"
PATHS = (CMAKE_PATH, JAVA_PATH, README_PATH)
MAX_SIZE = 2 * 1024 * 1024


def git(*args: str, data: bytes | None = None, index: Path | None = None) -> bytes:
    environment = dict(os.environ, GIT_OPTIONAL_LOCKS="0")
    if index is not None:
        environment["GIT_INDEX_FILE"] = str(index)
    result = subprocess.run(["git", *args], cwd=ROOT, env=environment,
                            input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf-8", "replace").strip()
                           or f"git {' '.join(args)} failed")
    return result.stdout


def regular_bytes(path: Path, limit: int | None = None) -> bytes:
    observed = path.lstat()
    reparse = getattr(observed, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    if not stat.S_ISREG(observed.st_mode) or reparse:
        raise ValueError(f"refusing symlink, reparse or non-regular file: {path}")
    if limit is not None and observed.st_size > limit:
        raise ValueError(f"{path}: source exceeds 2 MiB")
    with path.open("rb") as stream:
        data = stream.read(limit + 1) if limit is not None else stream.read()
    if limit is not None and len(data) > limit:
        raise ValueError(f"{path}: source exceeds 2 MiB")
    return data


def work_bytes(name: str) -> bytes:
    path = ROOT
    for part in Path(name).parts[:-1]:
        path = path / part
        observed = path.lstat()
        reparse = getattr(observed, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
        if not stat.S_ISDIR(observed.st_mode) or reparse:
            raise ValueError(f"refusing symlink, reparse or non-directory parent: {path}")
    return regular_bytes(ROOT / name, MAX_SIZE)


def source_text(data: bytes, label: str) -> str:
    if len(data) > MAX_SIZE:
        raise ValueError(f"{label}: source exceeds 2 MiB")
    return data.decode("utf-8")


def source_version(data: bytes, label: str) -> tuple[int, int, int]:
    text = source_text(data, label)
    if len(list(VERSION.finditer(text))) != 1:
        raise ValueError(f"{label}: expected exactly one project(JCE VERSION ...) declaration")
    value = version(text)
    if any(part > 255 for part in value):
        raise ValueError(f"{label}: each version component must fit the existing 8-bit ABI field")
    return value


def mirror_bytes(data: bytes, pattern, value: str, label: str) -> bytes:
    text = source_text(data, label)
    matches = list(pattern.finditer(text))
    if len(matches) != 1:
        raise ValueError(f"{label}: expected exactly one recognizable version mirror")
    start, end = matches[0].span(1)
    if pattern is JAVA and end < len(text) and (text[end].isalnum() or text[end] == "_"):
        raise ValueError(f"{label}: unrecognizable Java ABI literal")
    return (text[:start] + value + text[end:]).encode("utf-8")


def mirrors(sources: dict[str, bytes], value: tuple[int, int, int], label: str) -> dict[str, bytes]:
    packed = (value[0] << 24) | (value[1] << 16) | (value[2] << 8)
    result = {
        JAVA_PATH: mirror_bytes(sources[JAVA_PATH], JAVA, f"{packed:08X}", f"{label} {JAVA_PATH}"),
        README_PATH: mirror_bytes(sources[README_PATH], README, ".".join(map(str, value)),
                                  f"{label} {README_PATH}"),
    }
    check_mirrors({**sources, **result}, label)
    return result


def check_mirrors(sources: dict[str, bytes], label: str) -> None:
    errors = check_files(*(source_text(sources[name], f"{label} {name}") for name in PATHS))
    if errors:
        raise ValueError(f"{label}: synchronization did not satisfy the existing release gate: {'; '.join(errors)}")


def index_entries(index: Path | None = None) -> dict[str, tuple[str, str]]:
    if git("ls-files", "--unmerged", "-z", index=index):
        raise ValueError("refusing merge-conflicted index entries")
    entries = {}
    for record in git("ls-files", "--stage", "-z", "--", *PATHS, index=index).split(b"\0"):
        if not record:
            continue
        metadata, separator, encoded_path = record.partition(b"\t")
        if not separator:
            raise ValueError("unrecognizable Git index entry")
        mode, oid, stage = metadata.decode("ascii").split()
        name = encoded_path.decode("utf-8")
        if stage != "0" or mode not in ("100644", "100755") or name in entries:
            raise ValueError(f"refusing conflicted, symlink or non-regular index entry: {name}")
        entries[name] = (mode, oid)
    if set(entries) != set(PATHS):
        raise ValueError("all three release files must have regular tracked index entries")
    return entries


def index_sources(entries: dict[str, tuple[str, str]]) -> dict[str, bytes]:
    sources = {}
    for name, (_, oid) in entries.items():
        # Bound source blobs before reading them; the complete Git index may
        # legitimately be larger than the per-source limit.
        size = int(git("cat-file", "-s", oid))
        if size < 0 or size > MAX_SIZE:
            raise ValueError(f"staged {name}: source exceeds 2 MiB")
        data = git("cat-file", "blob", oid)
        if len(data) != size:
            raise ValueError(f"staged {name}: blob size changed during synchronization")
        sources[name] = data
    return sources


def unchanged_worktree(expected: dict[str, bytes]) -> None:
    for name, data in expected.items():
        if work_bytes(name) != data:
            raise ValueError(f"worktree changed during synchronization: {name}")


def replace_work_file(name: str, expected: bytes, updated: bytes) -> None:
    path = ROOT / name
    if work_bytes(name) != expected:
        raise ValueError(f"worktree changed during synchronization: {name}")
    mode = stat.S_IMODE(path.lstat().st_mode)
    descriptor, temporary_name = tempfile.mkstemp(prefix=".jce-version-", dir=path.parent)
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(updated)
        temporary.chmod(mode)
        if work_bytes(name) != expected:
            raise ValueError(f"worktree changed during synchronization: {name}")
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def apply_worktree(original: dict[str, bytes], updated: dict[str, bytes], finalize=None) -> None:
    changed = []
    try:
        unchanged_worktree(original)
        for name, data in updated.items():
            if data != original[name]:
                replace_work_file(name, original[name], data)
                changed.append(name)
        unchanged_worktree({**original, **updated})
        if finalize is not None:
            finalize()
    except BaseException as error:
        failures = []
        for name in reversed(changed):
            try:
                # Refuse to overwrite any edit made after our own replacement.
                replace_work_file(name, updated[name], original[name])
            except Exception as rollback_error:
                failures.append(str(rollback_error))
        if failures:
            raise RuntimeError(f"{error}; rollback refused: {'; '.join(failures)}") from error
        raise


def apply_staged(index_path: Path, original_index: bytes,
                 entries: dict[str, tuple[str, str]], staged: dict[str, bytes],
                 updated_index: dict[str, bytes], work: dict[str, bytes],
                 updated_work: dict[str, bytes]) -> None:
    # Prepare a complete replacement index while the real index's standard lock
    # excludes another Git writer. Git itself updates this private index copy.
    lock = index_path.with_name(index_path.name + ".lock")
    descriptor = os.open(lock, os.O_WRONLY | os.O_CREAT | os.O_EXCL,
                         stat.S_IMODE(index_path.lstat().st_mode))
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(original_index)
        if regular_bytes(index_path) != original_index:
            raise ValueError("Git index changed during synchronization")
        records = []
        for name, data in updated_index.items():
            if data != staged[name]:
                oid = git("hash-object", "-w", "--stdin", data=data).strip().decode("ascii")
                records.append(f"{entries[name][0]} {oid}\t{name}\0".encode("utf-8"))
        if records:
            git("update-index", "-z", "--index-info", data=b"".join(records), index=lock)
            actual_entries = index_entries(index=lock)
            actual_sources = index_sources(actual_entries)
            check_mirrors(actual_sources, "prepared staged")
            if (actual_sources != {**staged, **updated_index} or
                    any(actual_entries[name][0] != entries[name][0] for name in PATHS)):
                raise ValueError("prepared index differs from the reviewed version spans")

        def publish_index() -> None:
            if regular_bytes(index_path) != original_index:
                raise ValueError("Git index changed during synchronization")
            if records:
                os.replace(lock, index_path)

        apply_worktree(work, updated_work, publish_index)
    finally:
        lock.unlink(missing_ok=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--working", action="store_true", help="update working mirror spans without staging")
    mode.add_argument("--staged", action="store_true", help="update index and working mirror spans separately")
    parser.add_argument("--check", action="store_true", help="check the selected sources without writing")
    args = parser.parse_args(argv)
    try:
        if Path(os.fsdecode(git("rev-parse", "--show-toplevel").strip())).resolve() != ROOT:
            raise ValueError("release synchronizer must belong to the Git repository root")
        index_path = Path(os.fsdecode(git("rev-parse", "--git-path", "index").strip()))
        if not index_path.is_absolute():
            index_path = ROOT / index_path
        original_index = regular_bytes(index_path)
        entries = index_entries()
        work = {name: work_bytes(name) for name in PATHS}
        value = source_version(work[CMAKE_PATH], "worktree CMakeLists.txt")
        staged = {}
        updated_index = {}
        if args.staged:
            staged = index_sources(entries)
            value = source_version(staged[CMAKE_PATH], "staged CMakeLists.txt")
            if value != source_version(work[CMAKE_PATH], "worktree CMakeLists.txt"):
                raise ValueError("staged and worktree CMake versions differ; stage the intended version first")
            updated_index = mirrors(staged, value, "staged")
        updated_work = mirrors(work, value, "worktree")
        if regular_bytes(index_path) != original_index:
            raise ValueError("Git index changed during synchronization")
        changed_index = [name for name, data in updated_index.items() if data != staged[name]]
        changed_work = [name for name, data in updated_work.items() if data != work[name]]
        if args.check and (changed_index or changed_work):
            for label, names in (("staged", changed_index), ("worktree", changed_work)):
                for name in names:
                    print(f"FAIL: {label} version mirror needs synchronization: {name}", file=sys.stderr)
            return 1
        if not args.check and (changed_index or changed_work):
            if args.staged:
                apply_staged(index_path, original_index, entries, staged, updated_index, work, updated_work)
            else:
                apply_worktree(work, updated_work)
        print(f"release mirrors: PASS ({'staged' if args.staged else 'working'})")
        return 0
    except (OSError, ValueError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
