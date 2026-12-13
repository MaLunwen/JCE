#!/usr/bin/env python3
"""sort_i18n.py — Normalize + audit editor i18n JSON files.

Sorts keys alphabetically and groups them by the leading dotted segment
(``profiler.*``, ``project.*`` …). Groups are separated by a single blank
line so the file remains diff-friendly.

Default targets: full and preview catalogs under ``editor/resources/assets/i18n/``.

Examples:
    python tools/sort_i18n.py                   # in-place, default tree
    python tools/sort_i18n.py --check           # CI mode (non-zero on drift)
    python tools/sort_i18n.py --report          # key counts + en-based diff
    python tools/sort_i18n.py --report --strict # full-set parity and preview checks
    python tools/sort_i18n.py path/to/file.json # specific file(s)

CMake integration:
    Auto: editor builds depend on the ``jce_i18n_auto`` ALL-target which
          re-runs this script whenever any i18n JSON file changes
          (idempotent + stamp-driven).  Nobody has to remember to invoke it.
    cmake --build <build> --target i18n-sort   # apply normalization manually
    cmake --build <build> --target i18n-check  # CI gate (drift = failure)

Behaviour:
    * Top-level only — values may be strings or any JSON, untouched.
    * Keys without a ``.`` form their own group (sorted, kept first).
    * UTF-8 with ``ensure_ascii=False`` preserves CJK characters.
    * A leading UTF-8 BOM is tolerated on read and STRIPPED on write (a BOM
      counts as drift so ``--check`` flags it and the auto-sort step fixes it
      rather than hard-failing the build).
    * Idempotent: re-running on a sorted file is a no-op.
    * ``--check`` reports drifted files and exits 1 without writing.
    * ``--report`` lists UI keys and reserved ``_meta.*`` fields separately,
      then compares each locale's UI keys with en.json.
    * ``--strict`` (with ``--report`` or ``--check``) additionally exits 1 when
      a full-tier locale is missing an English key, has an unknown UI key,
      or a preview violates the
      core UI contract. --require-complete applies full coverage to previews too.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_DIR = REPO_ROOT / "editor" / "resources" / "assets" / "i18n"
CANONICAL = "en.json"          # the reference locale every other file syncs to
_BOM = b"\xef\xbb\xbf"


# Users must be able to find the language selector and essential menus in a
# preview. All other missing UI keys use the editor's normal fallback chain.
PREVIEW_CORE = {
    "_meta.nativeName", "language.native_name", "menu.file", "menu.edit",
    "menu.view", "menu.help", "preferences.language", "about.codecLabel",
    "about.codecExcluded", "common.cancel",
}


def catalog_paths(directory: Path) -> List[Path]:
    return sorted(directory.glob("*.json")) + sorted((directory / "preview").glob("*.json"))


def key_counts(keys) -> Tuple[int, int]:
    metadata = sum(k.startswith("_meta.") for k in keys)
    return len(keys) - metadata, metadata


def describe_keys(keys) -> str:
    ui, metadata = key_counts(keys)
    return f"UI keys={ui}, metadata fields={metadata}"


def preview_issues(data: dict, english: set) -> List[str]:
    unknown = sorted(k for k in data if k not in english and not k.startswith("_meta."))
    required = (PREVIEW_CORE & english) | {"_meta.nativeName"}
    missing = sorted(k for k in required if not isinstance(data.get(k), str) or not data[k].strip())
    empty = sorted(k for k, v in data.items() if not isinstance(v, str) or not v.strip())
    issues = []
    if unknown:
        issues.append(f"unknown keys: {', '.join(unknown)}")
    if missing:
        issues.append(f"required keys missing or empty: {', '.join(missing)}")
    if empty:
        issues.append(f"expected nonempty strings: {', '.join(empty)}")
    return issues


def _group_key(k: str) -> Tuple[int, str]:
    """Top-level prefix used for grouping. Non-dotted keys get an empty
    prefix and sort together as their own group."""
    if "." in k:
        return (1, k.split(".", 1)[0])
    return (0, "")


def render_sorted(data: Dict[str, object]) -> str:
    """Return a normalized JSON string for ``data``.

    Keys are alphabetically sorted with a blank line between groups
    (groups defined by the leading dotted segment).
    """
    keys = sorted(data.keys())
    lines: List[str] = ["{"]
    prev_group: Tuple[int, str] | None = None
    for i, k in enumerate(keys):
        grp = _group_key(k)
        if prev_group is not None and grp != prev_group:
            lines.append("")
        prev_group = grp
        # json.dumps each piece independently to preserve nested formatting
        # (current files are flat strings, but be tolerant).
        key_s = json.dumps(k, ensure_ascii=False)
        val_s = json.dumps(data[k], ensure_ascii=False)
        comma = "," if i < len(keys) - 1 else ""
        lines.append(f"    {key_s}: {val_s}{comma}")
    lines.append("}")
    lines.append("")  # trailing newline
    return "\n".join(lines)


def unique_keys(pairs: list) -> dict:
    data = {}
    for key, value in pairs:
        if key in data:
            raise ValueError(f"duplicate key: {key}")
        data[key] = value
    return data


def _load(path: Path) -> Tuple[Optional[Dict[str, object]], bool, str]:
    """Read a locale file tolerantly.

    Returns ``(data, had_bom, text)`` where ``data`` is the parsed object (or
    None on error), ``had_bom`` is True when the raw file began with a UTF-8
    BOM, and ``text`` is the BOM-stripped source text.  Decoding uses
    ``utf-8-sig`` so a stray BOM does not blow up the parser (it is normalized
    away on the next write instead of hard-failing the build).
    """
    raw = path.read_bytes()
    had_bom = raw.startswith(_BOM)
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as e:
        print(f"[error] {path}: not valid UTF-8 ({e})", file=sys.stderr)
        return None, had_bom, ""
    # Normalize CRLF/CR → LF so drift detection is line-ending agnostic on
    # Windows checkouts (git stores LF; render_sorted emits LF).  Without this
    # a CRLF working-tree file would look "drifted" against the LF render and
    # be rewritten on every run (non-idempotent).
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    try:
        data = json.loads(text, object_pairs_hook=unique_keys)
    except ValueError as e:
        print(f"[error] {path}: invalid JSON ({e})", file=sys.stderr)
        return None, had_bom, text
    if not isinstance(data, dict):
        print(f"[skip ] {path}: top-level is not an object", file=sys.stderr)
        return None, had_bom, text
    return data, had_bom, text


def process_file(path: Path, check: bool) -> bool:
    """Returns True if file is already normalized, False otherwise."""
    data, had_bom, text = _load(path)
    if data is None:
        # Distinguish "not an object" (benign) from a real parse error: the
        # message was already printed; a non-dict top level is tolerated.
        return text != "" and not had_bom and _is_non_object(path)

    rendered = render_sorted(data)
    # A file is normalized only when it is byte-identical to the canonical
    # rendering AND carries no BOM.  A BOM always counts as drift so it gets
    # stripped by the auto-sort step (instead of failing the build later).
    if rendered == text and not had_bom:
        print(f"[ok   ] {path}: {describe_keys(data)}")
        return True

    if check:
        reason = "has UTF-8 BOM" if had_bom else "would be reformatted"
        print(f"[drift] {path}: {reason}")
        return False

    # Write UTF-8 WITHOUT a BOM (encoding='utf-8' never emits one) and with
    # LF line endings.
    #
    # newline="" is load-bearing: without it, write_text applies the platform
    # line-ending translation, so every run on Windows rewrote all 15 locale
    # files as CRLF -- against .gitattributes, which mandates LF in the
    # repository AND the working tree.  Because this script runs from a
    # stamp-driven build step, that happened on every build that touched a
    # locale file, silently undoing any normalisation.
    path.write_text(rendered, encoding="utf-8", newline="")
    note = "stripped BOM, " if had_bom else ""
    print(f"[fix  ] {path}: {note}rewrote {describe_keys(data)}")
    return True


def _is_non_object(path: Path) -> bool:
    """True when the file parsed but its top level is not a dict (benign)."""
    try:
        return not isinstance(json.loads(path.read_bytes().decode("utf-8-sig")), dict)
    except Exception:
        return False


def _key_set(path: Path) -> Optional[set]:
    data, _bom, _text = _load(path)
    return set(data.keys()) if isinstance(data, dict) else None


def report_vs_en(files: List[Path], strict: bool, require_complete: bool = False) -> bool:
    """Report full-tier English-key parity and direct preview coverage.

    Full-tier catalogs must carry every English key. Previews must supply
    the core controls and may inherit the remaining UI. Use require_complete
    to apply the full coverage check to previews as well.
    """
    by_name = {f.name: f for f in files if f.parent.name != "preview"}
    en_path = by_name.get(CANONICAL) or (DEFAULT_DIR / CANONICAL)
    en_keys = _key_set(en_path)
    if en_keys is None:
        print(f"[error] canonical {en_path} unreadable — cannot audit", file=sys.stderr)
        return False

    others = sorted(f for f in files if f != en_path)
    print()
    en_ui = {k for k in en_keys if not k.startswith("_meta.")}
    print(f"── i18n key audit (canonical {CANONICAL}: {describe_keys(en_keys)}) ──")
    complete = True
    for f in others:
        keys = _key_set(f)
        if keys is None:
            print(f"  {f.name:<14} UNREADABLE")
            complete = False
            continue
        if f.parent.name == "preview":
            data, _, _ = _load(f)
            issues = preview_issues(data, en_keys)
            translated = len(keys & en_ui)
            total = len(en_ui)
            print(f"  preview/{f.name:<14} {translated}/{total} direct UI keys")
            for issue in issues:
                print(f"      - {issue}")
            if issues or (require_complete and translated < total):
                complete = False
            continue
        missing = sorted(en_ui - keys)
        if "_meta.nativeName" in en_keys and "_meta.nativeName" not in keys:
            missing.append("_meta.nativeName")
        extra = sorted(k for k in keys - en_keys if not k.startswith("_meta."))
        flag = "OK" if not missing else f"MISSING {len(missing)}"
        extra_s = f", +{len(extra)} extra" if extra else ""
        print(f"  {f.name:<14} {describe_keys(keys)}  [{flag}]{extra_s}")
        for k in missing[:15]:
            print(f"      - missing: {k}")
        if len(missing) > 15:
            print(f"      ... and {len(missing) - 15} more missing")
        for k in extra[:8]:
            print(f"      + extra:   {k}")
        if len(extra) > 8:
            print(f"      ... and {len(extra) - 8} more extra")
        if missing or extra:
            complete = False

    print(f"── {'catalog coverage requirements passed' if complete else 'INCOMPLETE or invalid catalogs above'} ──")
    if strict and not complete:
        print("[strict] catalog coverage requirements failed", file=sys.stderr)
    return complete


# Baseline of full editor locales shipped with JCE V7. Additional locales can
# still be added and discovered automatically, including new previews.
SHIPPED_LOCALES = frozenset(
    "ar bg cs da de el en es es_419 fi fr hu id it ja ko ms nl no pl pt pt_br "
    "ro ru sv sw th tr uk vi zh_cn zh_tw".split()
)
ENGLISH_FUNCTION_WORD = re.compile(
    r"\b(?:the|your|this|their|these|you|takes|when|will|must|with|only|cannot|does)\b",
    re.IGNORECASE | re.ASCII,
)


def check_shipped_catalogs(directory: Path) -> bool:
    paths = {p.stem: p for p in directory.glob("*.json")}
    missing = SHIPPED_LOCALES - paths.keys()
    if missing:
        print("Missing complete editor locale(s): " + ", ".join(sorted(missing)), file=sys.stderr)
    if "en" not in paths:
        return False
    try:
        source, _, _ = _load(paths["en"])
    except (ValueError, OSError):
        return False
    if source is None:
        return False
    # Identical brands, units, keyboard chords and valid cognates are normal.
    # A whole descriptive English sentence copied into a translation deserves review.
    sentences = {k:v for k,v in source.items() if isinstance(v,str)
                 and not k.startswith("_meta.") and ENGLISH_FUNCTION_WORD.search(v)
                 and len(re.findall(r"[A-Za-z]{2,}", v)) >= 5}
    ok = not missing
    for code in sorted(SHIPPED_LOCALES.intersection(paths) - {"en"}):
        try:
            table, _, _ = _load(paths[code])
        except (ValueError, OSError):
            ok = False
            continue
        if table is None:
            ok = False
            continue
        for k, v in sentences.items():
            if table.get(k) == v:
                print(f"{code}: untranslated English description at {k}", file=sys.stderr)
                ok = False
    return ok


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="*", type=Path,
                    help="JSON files (default: all full and preview editor catalogs)")
    ap.add_argument("--check", action="store_true",
                    help="exit non-zero if any file would be reformatted")
    ap.add_argument("--report", action="store_true",
                    help="print per-locale key counts + en.json-based missing/extra diff")
    ap.add_argument("--strict", action="store_true",
                    help="enforce full locale coverage and the preview contract")
    ap.add_argument("--require-complete", action="store_true",
                    help="require complete English-key parity for preview catalogs as well")
    args = ap.parse_args()
    if args.require_complete:
        args.strict = True

    targets: List[Path] = list(args.files) if args.files else \
        catalog_paths(DEFAULT_DIR)
    if not targets:
        print(f"no JSON files found in {DEFAULT_DIR}", file=sys.stderr)
        return 1

    all_ok = True
    total_ui = 0
    total_metadata = 0
    for path in targets:
        if not path.is_file():
            print(f"[error] {path}: not found", file=sys.stderr)
            all_ok = False
            continue
        ks = _key_set(path)
        if ks is not None:
            ui, metadata = key_counts(ks)
            total_ui += ui
            total_metadata += metadata
        if not process_file(path, args.check):
            all_ok = False

    print(f"[total] {len(targets)} file(s), UI entries={total_ui}, metadata fields={total_metadata}")

    sync_ok = True
    if args.report or args.strict:
        sync_ok = report_vs_en(targets, args.strict, args.require_complete)

    if args.strict and not args.files:
        sync_ok = check_shipped_catalogs(DEFAULT_DIR) and sync_ok

    if not all_ok:
        return 1
    if args.strict and not sync_ok:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
