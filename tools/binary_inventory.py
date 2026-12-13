"""Collect measured artifacts and compare matched paths across release directories."""
from __future__ import annotations

from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import stat
import tempfile
import zipfile

try:
    from .binary_layout import inspect_file
except ImportError:  # script invocation
    from binary_layout import inspect_file


SCHEMA = "jce.binary-inventory.v1"


def range_totals(row):
    amounts = Counter()
    for span in row.get("ranges", []):
        amounts[(span["kind"], span["name"])] += span["bytes"]
    return amounts


def compare(before, after):
    if before.get("schema") != SCHEMA:
        raise ValueError("baseline must be a jce.binary-inventory.v1 report")
    old = {row["path"]: row for row in before["files"]}
    new = {row["path"]: row for row in after["files"]}
    unknown = set(before.get("unmeasured_files", {})) | set(after.get("unmeasured_files", {}))
    diffs = []
    for key in sorted((old.keys() | new.keys()) - unknown):
        a, b = old.get(key, {}), new.get(key, {})
        if a.get("sha256") == b.get("sha256"):
            continue
        sections = range_totals(b)
        sections.subtract(range_totals(a))
        diffs.append({"path": key, "state": "changed" if a and b else "added" if b else "removed",
                      "before_sha256": a.get("sha256"), "after_sha256": b.get("sha256"),
                      "before_format": a.get("format"), "after_format": b.get("format"),
                      "before_target": a.get("target"), "after_target": b.get("target"),
                      "before_bytes": a.get("file_bytes", 0), "after_bytes": b.get("file_bytes", 0),
                      "delta": b.get("file_bytes", 0)-a.get("file_bytes", 0),
                      "range_deltas": [{"kind": k, "name": n, "delta": delta}
                                       for (k, n), delta in sorted(sections.items()) if delta]})
    result = {"total_delta": None if unknown else after["total_file_bytes"] - before["total_file_bytes"],
              "files": diffs}
    if unknown:
        result["uncompared_paths"] = sorted(unknown)
    return result


def absolute(path):
    # Resolve the containing directory; retain a final symlink as its own entry.
    path = Path(path)
    if path.name in ("", ".."):
        return path.resolve()
    return path.parent.resolve() / path.name


def collect(inputs, excluded):
    found = set()
    links = {}
    def on_error(error):
        raise error
    for arg in inputs:
        path = absolute(arg)
        if path in excluded:
            raise ValueError(f"input is also a report output or baseline: {arg}")
        if path.is_symlink():
            links[path] = os.readlink(path)
        elif path.is_dir():
            for base, dirs, files in os.walk(path, onerror=on_error):
                for child in dirs.copy():
                    target = Path(base)/child
                    if target.is_symlink():
                        links[target] = os.readlink(target)
                        dirs.remove(child)
                for child in files:
                    target = Path(base)/child
                    if target in excluded:
                        continue
                    if target.is_symlink():
                        links[target] = os.readlink(target)
                    elif stat.S_ISREG(target.stat().st_mode):
                        found.add(target)
                    else:
                        raise ValueError(f"special file in inventory: {target}")
        elif path.is_file():
            found.add(path)
        else:
            raise ValueError(f"missing or nonregular inventory input: {arg}")
    return found, links


def inventory(inputs, root, output, baseline, map_pairs, parse_attribution, *, discovered_products=False):
    """Write the complete inventory atomically. Inputs may be files or release directories."""
    output = absolute(output)
    root = Path(root).resolve()
    excluded = {output}
    if baseline:
        baseline = absolute(baseline)
        if baseline == output:
            raise ValueError("output and comparison baseline must use different files")
        excluded.add(baseline)
    if discovered_products:
        # The consumer collector already enumerated ordinary absolute product paths.
        # Avoid a second directory walk/stat pass. A product may disappear meanwhile.
        files, links = set(inputs), {}
        if files & excluded:
            raise ValueError("inventory includes report output or baseline")
    else:
        files, links = collect(inputs, excluded)
    maps = {}
    for arg in map_pairs:
        if isinstance(arg, str):
            target, sep, value = arg.partition("=")
        else:  # Native paths may contain an equals sign.
            target, value = arg
            sep = "="
        target = absolute(target)
        if not sep or not value or target in maps or target not in files:
            raise ValueError(f"expected a unique measured-binary=map pair: {arg}")
        maps[target] = absolute(value)
    def key(path):
        return path.relative_to(root).as_posix()
    rows = []
    unmeasured = {}
    for path in sorted(files):
        try:
            if discovered_products and (path.is_symlink() or not path.is_file()):
                raise ValueError("no longer an ordinary file")
            row = {"path": key(path), **inspect_file(path, keep_layout_error=discovered_products)}
        except (OSError, ValueError, zipfile.BadZipFile) as exc:
            if discovered_products:
                unmeasured[key(path)] = str(exc)
                continue
            raise ValueError(f"cannot measure {path}: {exc}") from exc
        if path in maps:
            source = maps[path]
            attribution = {"path": os.path.relpath(source, root) if source.is_relative_to(root) else str(source)}
            try:
                # FAT-family timestamps have a two-second granularity. A gap is a
                # warning only; timestamps cannot establish which invocation linked a file.
                lag_ns = path.stat().st_mtime_ns - source.stat().st_mtime_ns
                attribution["binary_minus_map_mtime_ns"] = lag_ns
                attribution["freshness"] = "possibly_stale" if lag_ns > 2_000_000_000 else "unverified"
                raw = source.read_bytes()
                attribution["sha256"] = hashlib.sha256(raw).hexdigest()
                text = raw.decode("utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig", errors="replace")
                del raw
                attribution.update(parse_attribution(text))
                attribution["status"] = "available"
            except (OSError, ValueError) as exc:
                attribution.update({"status": "unavailable", "reason": str(exc)})
            row["link_map"] = attribution
        rows.append(row)
    result = {"schema": SCHEMA, "total_file_bytes": sum(r["file_bytes"] for r in rows),
              "files": rows, "symlinks": [{"path": key(p), "target": target} for p, target in sorted(links.items())],
              "accounting": "Sum of named regular file lengths. Within each file, ranges partition all stored bytes. Nested slices, mapped segments, memory-only sections and linker-map estimates are separate views. Symbolic links are listed without traversing their targets."}
    if unmeasured:
        result["unmeasured_files"] = unmeasured
    if baseline:
        result["comparison"] = compare(json.loads(baseline.read_bytes()), result)
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp = None
    try:
        with tempfile.NamedTemporaryFile("w", dir=output.parent, delete=False, encoding="utf-8") as stream:
            tmp = Path(stream.name)
            json.dump(result, stream, ensure_ascii=True, indent=2)
            stream.write("\n")
        os.replace(tmp, output)
    finally:
        if tmp:
            tmp.unlink(missing_ok=True)
    return result
