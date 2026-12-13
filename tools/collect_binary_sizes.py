#!/usr/bin/env python3
"""Measure existing build products and deployed files for JCE and its consumers."""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
import tempfile

if __package__:
    from .binary_inventory import compare, inventory
    from .gen_binsize_report import map_attribution
else:
    from binary_inventory import compare, inventory
    from gen_binsize_report import map_attribution


IGNORED = {".git", ".conan", ".conan2", ".venv", "node_modules", "CMakeFiles",
           "_deps", "__pycache__", ".cache", ".gradle"}
SUFFIXES = {".exe", ".dll", ".dylib", ".so", ".a", ".lib", ".wasm", ".pak", ".elf",
            ".pdb", ".jbundle", ".apk", ".aar", ".aab", ".ipa", ".dwp", ".debug", ".jar"}
MAGICS = {b"\x7fELF", b"\0asm", b"\xfe\xed\xfa\xce", b"\xfe\xed\xfa\xcf",
          b"\xce\xfa\xed\xfe", b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe",
          b"\xca\xfe\xba\xbf", b"\xbe\xba\xfe\xca", b"\xbf\xba\xfe\xca"}
SCHEMA = "jce.consumer-sizes.v1"
ERRORS = (OSError, UnicodeError, ValueError, TypeError, AttributeError, KeyError)


def ordinary(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return True
    return not (stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400)


def within(path, root):
    """Only accept lexical descendant paths with ordinary existing ancestors."""
    if not path.is_absolute() or ".." in path.parts or not path.is_relative_to(root):
        return False
    pos = root
    for part in path.relative_to(root).parts:
        pos /= part
        if not ordinary(pos):
            return False
    return True


def walk(root, skip, issues, excluded_caches=None):
    for base, dirs, files in os.walk(root, onerror=lambda err: issues.append(str(err))):
        here = Path(base)
        if excluded_caches is not None:
            # xp_editor.py owns this exact package-store location and its marker.
            if (here == root/"compat"/"conan-xp-llvm-msvcrt-store" or
                    ".jce-xp-editor-store.json" in files or ".jce-toolchain-overlay.json" in files):
                excluded_caches.append(here.relative_to(root.parent).as_posix())
                dirs.clear()
                continue
        dirs[:] = sorted(d for d in dirs if d not in IGNORED and d not in skip and ordinary(here/d))
        yield here, sorted(files)


def projects(root, extra, issues):
    found = {root}
    for here, names in walk(root, {"build", "dist", "reports"}, issues):
        if "jce_project.json" in names and ordinary(here/"jce_project.json"):
            found.add(here)
    for path in extra:
        path = path.resolve(strict=True)
        if not path.is_dir():
            raise ValueError(f"expected a project directory: {path}")
        found.add(path)
    return sorted(found)


def is_product(path):
    if path.suffix.lower() in SUFFIXES or re.search(r"[.]so(?:[.][0-9A-Za-z_-]+)+$", path.name, re.I):
        return True
    # Extensionless ELF/Mach-O products can lose their executable bit on a host transfer.
    if not path.suffix or os.access(path, os.X_OK):
        with path.open("rb") as stream:
            return stream.read(4) in MAGICS
    return False


def cmake_cache(cache):
    result = {}
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"^([^#/:=]+):[^=]+=(.*)$", line)
        if match:
            result[match[1]] = match[2]
    return result


def cmake_true(value):
    value = value.strip().upper()
    return value not in {"", "0", "OFF", "NO", "FALSE", "N", "IGNORE", "NOTFOUND"} and not value.endswith("-NOTFOUND")


def inspect_index(project, index, products, maps, targets, missing, issues, ambiguous):
    cache = index.parent.parent/"CMakeCache.txt"
    if not within(cache, project) or not cache.is_file():
        issues.append(f"{index.relative_to(project)}: missing or linked CMake cache")
        return
    if not cmake_true(cmake_cache(cache).get("JCE_EMIT_LINK_MAP", "")):
        return
    for n, row in enumerate(index.read_text(encoding="utf-8").splitlines(), 1):
        origin = f"{index.relative_to(project)}:{n}"
        parts = row.split("\t")
        if len(parts) != 4 or not all(parts[:3]):
            issues.append(f"{origin}: expected target, type, artifact and optional map")
            continue
        target, kind, filename, mapname = parts
        artifact = Path(filename)
        if not any(within(artifact, project/area) and ordinary(project/area) for area in ("build", "dist")):
            issues.append(f"{origin}: refused artifact outside build/dist or through a link: {filename}")
            continue
        rel = artifact.relative_to(project).as_posix()
        targets.setdefault(rel, set()).add(target)
        if not artifact.is_file():
            missing.append({"target": target, "type": kind, "path": rel})
            continue
        products.add(artifact)
        if not mapname:
            continue
        link_map = Path(mapname)
        if not within(link_map, index.parent):
            issues.append(f"{origin}: refused map outside reports or through a link: {mapname}")
            continue
        if artifact.suffix.lower() in (".js", ".html"):
            wasm = artifact.with_suffix(".wasm")
            if within(wasm, project) and wasm.is_file():
                artifact = wasm
                products.add(wasm)
                targets.setdefault(wasm.relative_to(project).as_posix(), set()).add(target)
        if artifact in maps and maps[artifact] != link_map:
            ambiguous.add(artifact)
            issues.append(f"{origin}: multiple possible maps for {artifact.name}")
        else:
            maps[artifact] = link_map


def matches_required_editor_map(exe, link_map):
    # MSVC builds always emit the editor /MAP even with optional maps OFF.
    # An obsolete map may remain in the cache; require the embedded COFF stamp.
    with exe.open("rb") as stream:
        if stream.read(2) != b"MZ":
            return False
        stream.seek(60)
        address = stream.read(4)
        if len(address) != 4:
            return False
        stream.seek(int.from_bytes(address, "little"))
        header = stream.read(12)
    if len(header) != 12 or header[:4] != b"PE\0\0":
        return False
    with link_map.open("rb") as stream:
        stamp = re.search(rb"(?im)^\s*Timestamp is ([a-f0-9]+)\b", stream.read(16384))
    return bool(stamp and int(stamp[1], 16) == int.from_bytes(header[8:], "little"))


def discover(project, excluded_caches=None):
    products, maps, targets, indices, boms = set(), {}, {}, [], []
    missing, issues, ambiguous = [], [], set()
    for folder in ("build", "dist"):
        root = project/folder
        if not ordinary(root) or not root.is_dir():
            continue
        for here, names in walk(root, (), issues, excluded_caches if folder == "build" else None):
            for name in names:
                path = here/name
                try:
                    if not ordinary(path) or not path.is_file():
                        continue
                    if here.name == "reports" and name.startswith("size-targets-") and path.suffix == ".tsv":
                        indices.append(path)
                    elif name.endswith("_bom.json"):
                        boms.append(path)
                    if folder == "dist" or is_product(path):
                        products.add(path)
                except OSError as error:
                    issues.append(f"{path}: {error}")
    for index in indices:
        try:
            inspect_index(project, index, products, maps, targets, missing, issues, ambiguous)
        except ERRORS as error:
            issues.append(f"{index.relative_to(project)}: {error}")
    # Pre-index editor caches can identify their configured output directory.
    for exe in sorted(products):
        if exe in maps or exe.name.lower() not in ("jce_editor", "jce_editor.exe"):
            continue
        obj = exe.parent.parent/"obj"/exe.parent.name
        mp, cache = obj/"reports"/"JCE_Editor.map", obj/"CMakeCache.txt"
        try:
            if within(cache, project) and within(mp, project) and cache.is_file() and mp.is_file():
                settings = cmake_cache(cache)
                declared = settings.get("JCE_EDITOR_ARTIFACT_DIR", "")
                if declared and (obj/declared).resolve() == exe.parent:
                    if cmake_true(settings.get("JCE_EMIT_LINK_MAP", "ON")) or matches_required_editor_map(exe, mp):
                        maps[exe] = mp
        except ERRORS as error:
            issues.append(f"{cache}: {error}")
    for path in ambiguous:
        maps.pop(path, None)
    return sorted(products), maps, targets, boms, missing, issues


def pak_bom(path):
    doc = json.loads(path.read_bytes())
    if doc.get("schema") != "jce.pakbom.v1":
        return None
    rows, size, totals = doc["entries"], doc["file_size"], doc["totals"]
    if not isinstance(rows, list) or not isinstance(size, int) or size < 0 or not isinstance(totals, dict):
        raise ValueError("incomplete PAK size/entry metadata")
    keys = ("path", "path_hash", "data_offset", "original_size", "stored_size", "duplicate", "verified")
    entries = []
    for i, row in enumerate(rows):
        if not isinstance(row, dict) or not all(isinstance(row.get(k), int) and row[k] >= 0
                                                for k in ("data_offset", "original_size", "stored_size")):
            raise ValueError(f"incomplete PAK entry {i}")
        if row["data_offset"] + row["stored_size"] > size:
            raise ValueError(f"out-of-bounds PAK entry {i}")
        entries.append({k:row[k] for k in keys if k in row})
    return {"file_size":size, "totals":totals, "entries":entries}


def write_file(path, text):
    tmp = None
    try:
        with tempfile.NamedTemporaryFile("w", encoding="utf-8", dir=path.parent, delete=False) as stream:
            tmp = Path(stream.name)
            stream.write(text)
        os.replace(tmp, path)
    finally:
        if tmp:
            tmp.unlink(missing_ok=True)


def summary(row):
    result = {"path": row["path"], "format": row["format"], "target": row.get("target", {}),
              "file_bytes": row["file_bytes"]}
    sizes = Counter()
    for span in row["ranges"]:
        sizes[(span["kind"], span["name"])] += span["bytes"]
    result["largest_ranges"] = [{"kind": k, "name": n, "bytes": v} for (k,n),v in sizes.most_common(5)]
    link_map = row.get("link_map", {})
    result["map_status"] = link_map.get("status", "not_supplied")
    if result["map_status"] == "available":
        result["map_freshness"] = link_map.get("freshness", "unverified")
        result["map_format"] = link_map["format"]
        result["map_path"] = link_map["path"]
        result["largest_mapped_modules"] = [{"name": m["name"], "bytes": m["size"]}
                                             for m in link_map["mapped"]["modules"][:5]]
    return result


def locations(rows):
    totals = {k: {"bytes":0,"files":0} for k in ("build", "dist")}
    for row in rows:
        area = row["path"].split("/", 1)[0]
        totals[area]["bytes"] += row["file_bytes"]
        totals[area]["files"] += 1
    return totals


def editor_path(path, targets):
    return (Path(path).name.casefold() in {"jce_editor", "jce_editor.exe"}
            or any(t.casefold() == "jce_editor" for t in targets.get(path, ())))


def summarize_inventory(record, result, prior_rows, prior_editors, targets, prior_unknown=()):
    previous = {row["path"]:row for row in prior_rows or []}
    current = {row["path"]:row for row in result["files"]}
    unknown = set(result.get("unmeasured_files", {}))
    incomplete_areas = {path.split("/", 1)[0] for path in unknown.union(prior_unknown)}
    base_totals = locations(previous.values())
    record["locations"] = locations(current.values())
    for key, area in record["locations"].items():
        before = base_totals[key]["bytes"] if prior_rows is not None else None
        area.update(before_bytes=before, delta_bytes=None if before is None or key in incomplete_areas else area["bytes"]-before)
    record["largest_files"] = {}
    for area in ("build", "dist"):
        files = [r for r in current.values() if r["path"].startswith(area+"/")]
        files.sort(key=lambda r: -r["file_bytes"])
        record["largest_files"][area] = [summary(r) for r in files[:3]]
    editors = []
    for key in sorted(k for k in current.keys() | previous.keys() if editor_path(k,targets) or k in prior_editors):
        new, old = current.get(key), previous.get(key)
        before = old["file_bytes"] if old else 0 if prior_rows is not None else None
        after = new["file_bytes"] if new else 0
        state = "observed" if prior_rows is None else "removed" if not new else "added" if not old else (
            "unchanged" if old["sha256"] == new["sha256"] else "changed")
        row = summary(new or old)
        row.update(status=state, before_bytes=before, after_bytes=after,
                   delta_bytes=None if before is None else after-before,
                   before_sha256=old["sha256"] if old else None, after_sha256=new["sha256"] if new else None)
        if key in unknown or key in prior_unknown:
            row["status"] = "incomplete"
            row["delta_bytes"] = None
            if key in unknown:
                row["after_bytes"] = None
            if key in prior_unknown:
                row["before_bytes"] = None
        editors.append(row)
    record["editors"] = editors


def label(text):
    return str(text).replace("\\","/").replace("|",r"\|").replace("`","'").replace("\n"," ").replace("\r"," ")


def human_report(overview):
    lines = ["# JCE 二进制体积", "", "下表按路径统计普通文件的磁盘字节。build 与 dist 分列；同一产品的两份副本分别计数。区间详情和 SHA-256 见各项目 inventory 文件。",
             "", "| 项目 | 状态 | build 字节 | dist 字节 | 对比基线 build / dist 增减 |", "|---|---|---:|---:|---:|"]
    def n(value):
        return "—" if value is None else f"{value:,}"
    for proj in overview["projects"]:
        b,d = (proj.get("locations",{}).get(k,{}) for k in ("build","dist"))
        lines.append(f"| {label(proj['project'])} | {proj['state']} | {n(b.get('bytes'))} | {n(d.get('bytes'))} | {n(b.get('delta_bytes'))} / {n(d.get('delta_bytes'))} |")
    def detail(row):
        pieces = "、".join(f"{label(s['name'])} {n(s['bytes'])}" for s in row["largest_ranges"][:3])
        text = [f"  {row['format']} 主要文件区间（字节）为 {pieces or '无'}。"]
        if row["map_status"] == "available":
            mods = "、".join(f"{label(s['name'])} {n(s['bytes'])}" for s in row["largest_mapped_modules"][:3])
            text.append(f"  链接 map `{label(row['map_path'])}` 的主要模块贡献（字节）为 {mods or '无'}。")
            if row.get("map_freshness") == "possibly_stale":
                text.append("  map 修改时间明显早于成品，归属可能来自旧构建。")
        return text
    for proj in overview["projects"]:
        lines += ["", "## "+label(proj["project"]), ""]
        for row in proj.get("editors", []):
            lines.append(f"- 编辑器 `{label(row['path'])}`　基线 {n(row['before_bytes'])} 字节，当前 {n(row['after_bytes'])} 字节，变化 {n(row['delta_bytes'])} 字节。")
            lines.extend(detail(row))
            if row["map_status"] != "available":
                lines.append("  此快照没有可用的链接 map。")
        editor_keys = {r["path"] for r in proj.get("editors", ())}
        for area in ("build","dist"):
            for row in proj.get("largest_files",{}).get(area, ()):
                if row["path"] not in editor_keys:
                    lines.append(f"- `{label(row['path'])}`　{n(row['file_bytes'])} 字节。")
                    lines.extend(detail(row))
        missing = proj.get("missing_configured_outputs", ())
        if missing:
            lines.append(f"- 已配置但未找到成品的目标有 {len(missing)} 项，名称和预期路径见 consumers.json。")
        if proj['state']=="no_built_artifacts":
            lines.append("- 本次未找到已构建的产物。")
        for issue in proj.get("issues", ()):
            lines.append("- 诊断："+label(issue))
    if overview.get("issues"):
        lines += ["","## 收集诊断",""] + ["- "+label(s) for s in overview["issues"]]
    return "\n".join(lines)+"\n"


def collect_project(key, owner, dest, baseline, old_record, present=True):
    name = "inventory-"+hashlib.sha256(key.encode()).hexdigest()[:16]+".json"
    excluded_caches = []
    products, maps, targets, boms, missing, issues = discover(owner, excluded_caches) if present else ([], {}, {}, [], [], [])
    previous = baseline/name if old_record is not None else None
    prior = None
    if previous:
        try:
            if old_record.get("inventory") != name:
                raise ValueError("previous summary has no complete inventory for this project")
            if not within(previous, baseline):
                raise ValueError("linked or invalid baseline inventory")
            prior = json.loads(previous.read_bytes())
            if prior["schema"] != "jce.binary-inventory.v1" or not isinstance(prior["files"], list):
                raise ValueError("unexpected baseline schema")
        except ERRORS as error:
            issues.append(f"cannot use baseline {name}: {error}")
            prior, previous = None, None
    record = {"project":key, "state":"measured" if products else "no_built_artifacts" if present else "project_removed",
              "files":len(products), "missing_configured_outputs":missing, "issues":issues,
              "configured_targets":{k:sorted(v) for k,v in targets.items()}}
    if excluded_caches:
        record["excluded_build_caches"] = excluded_caches
    try:
        result = inventory(products, owner, dest/name, previous,
                           sorted(maps.items()), map_attribution, discovered_products=True)
        if baseline and old_record is None:
            empty = {"schema":result["schema"], "files":[], "total_file_bytes":0}
            result["comparison"] = compare(empty, result)
            write_file(dest/name, json.dumps(result, ensure_ascii=True, indent=2)+"\n")
        record["inventory"] = name
        prior_rows = prior["files"] if prior is not None else [] if baseline and old_record is None else None
        old_editors = {r["path"] for r in (old_record or {}).get("editors", [])}
        summarize_inventory(record, result, prior_rows, old_editors, targets,
                            prior.get("unmeasured_files", {}) if prior else ())
        for path, reason in result.get("unmeasured_files", {}).items():
            issues.append(f"{path}: not measured: {reason}")
        for row in result["files"]:
            if "layout_error" in row:
                issues.append(f"{row['path']}: size and SHA-256 measured, layout unavailable: {row['layout_error']}")
            mp = row.get("link_map", {})
            if mp.get("freshness") == "possibly_stale":
                lag = mp["binary_minus_map_mtime_ns"] / 1_000_000_000
                issues.append(f"{row['path']}: map may be stale (mtime precedes binary by {lag:.3f} seconds)")
            if mp.get("status") == "unavailable":
                issues.append(f"{row['path']}: {mp.get('reason', 'map unavailable')}")
    except ERRORS as error:
        issues.append(f"artifact measurement failed: {error}")
        record["state"] = "measurement_failed"
    packs = {}
    for path in boms:
        try:
            detail = pak_bom(path)
            if detail is not None:
                packs[path.relative_to(owner).as_posix()] = detail
        except ERRORS as error:
            issues.append(f"{path.relative_to(owner)}: {error}")
    if packs:
        record["pak_boms"] = name.replace("inventory-", "pak-contents-")
        write_file(dest/record["pak_boms"], json.dumps(packs, ensure_ascii=True, indent=2)+"\n")
    return record


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
    p.add_argument("--project", type=Path, action="append", default=[], help="Additional external project root; repeatable")
    p.add_argument("--output", type=Path, required=True, help="Directory outside scanned build/dist trees")
    p.add_argument("--compare", type=Path, help="Prior collector output directory")
    p.add_argument("--strict", action="store_true", help="Return nonzero for optional metadata issues after writing all reports")
    args = p.parse_args(argv)
    repo, dest = args.repo.resolve(strict=True), args.output.resolve()
    if not repo.is_dir():
        p.error("--repo must be a directory")
    errors = []
    owners = projects(repo, args.project, errors)
    baseline = args.compare.resolve() if args.compare else None
    previous = {}
    if baseline:
        if baseline == dest:
            p.error("baseline and output directories must differ")
        try:
            source = baseline/"consumers.json"
            if not within(source,baseline):
                raise ValueError("linked baseline summary")
            doc = json.loads(source.read_bytes())
            if doc["schema"] != SCHEMA or not isinstance(doc["projects"], list):
                raise ValueError("unexpected collector schema")
            previous = {r["project"]:r for r in doc["projects"]}
        except ERRORS as error:
            p.error(f"cannot use comparison baseline: {error}")
    if any(dest.is_relative_to(owner/d) for owner in owners for d in ("build","dist")):
        p.error("--output must be outside scanned build/dist trees")
    dest.mkdir(parents=True,exist_ok=True)
    overview = {"schema":SCHEMA, "projects":[], "issues":errors,
                "scope":"Named build products and deployed files in each owner's dist. Per-path lengths. Separate runtime segments, link-map and PAK views are non-additive."}
    for owner in owners:
        key = owner.relative_to(repo).as_posix() if owner.is_relative_to(repo) else owner.as_posix()
        overview["projects"].append(collect_project(key, owner, dest, baseline, previous.pop(key, None)))
    for key, old_record in previous.items():
        rel = Path(key)
        if rel.is_absolute() or not within(repo/rel, repo):
            overview["projects"].append({"project":key,"state":"outside_current_selection","issues":[]})
        else:
            overview["projects"].append(collect_project(key, repo/rel, dest, baseline, old_record, present=False))
    failed = any(row["state"] == "measurement_failed" for row in overview["projects"])
    partial = bool(errors or any(row["issues"] for row in overview["projects"]))
    overview["status"] = "measurement_failed" if failed else "partial" if partial else "complete"
    write_file(dest/"consumers.json", json.dumps(overview,indent=2,ensure_ascii=True)+"\n")
    write_file(dest/"overview.md", human_report(overview))
    print(f"Consumer inventory ({overview['status']}): {dest/'consumers.json'}")
    print("Size overview:", dest/"overview.md")
    return int(failed or (args.strict and partial))


if __name__ == "__main__":
    sys.exit(main())
