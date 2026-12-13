#!/usr/bin/env python3
"""Check or normalize LF in Git-visible first-party workspace text, without staging.

Effective Git attributes protect binary files, vendored sources and intentional
CRLF checkouts such as Windows batch files. --check (default) exits 1 on drift,
--fix writes changed working files. Errors exit 2.
"""
import argparse
import os
import re
from pathlib import Path
import stat
import subprocess
import sys
import tempfile


_PROTECTED = {".git", "third_party", "zkm-vmp", "node_modules", "__pycache__", ".vs", ".jce"}
_LOCAL_ROOTS = {"_workspace", "build", "build_standalone", "dist", "out", "artifacts",
                "_cooked", "reports", ".scannerwork", ".binsize_history", ".playwright-mcp"}
_CONTROLS = re.compile(rb"[\x00-\x08\x0e-\x1f\x7f]")
_MEDIA_BINARY = {".heic", ".heif", ".mid", ".midi"}
_BINARY_PREFIXES = (b"\xff\xfe", b"\xfe\xff", b"\x00\x00\xfe\xff", b"%PDF-",
                    b"PK\x03\x04", b"PK\x05\x06", b"\x89PNG\r\n\x1a\n",
                    b"\x7fELF", b"GIF87a", b"GIF89a", b"RIFF", b"OggS")


def is_text(data, attr=None):
    """Git text attributes plus byte safeguards; legacy 8-bit text stays in its encoding."""
    attr = attr or {}
    return (attr.get("text") != "unset" and not data.startswith(_BINARY_PREFIXES)
            and _CONTROLS.search(data) is None)


def normalized(data, eol="lf"):
    """Change newline byte sequences only, preserving BOM and final-newline state."""
    lf = data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    return lf.replace(b"\n", b"\r\n") if eol == "crlf" else lf


def _git(root, *args, data=None):
    result = subprocess.run(["git", *args], cwd=root, input=data, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode:
        raise RuntimeError(os.fsdecode(result.stderr).strip() or "Git command failed")
    return result.stdout


def _special(info):
    return (stat.S_ISLNK(info.st_mode) or
            bool(getattr(info, "st_file_attributes", 0) &
                 getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)))


def _protected(name):
    rel = Path(name)
    return (not rel.parts or rel.is_absolute() or rel.drive or ".." in rel.parts or
            any(p.casefold() in _PROTECTED for p in rel.parts) or
            rel.parts[0].casefold() in _LOCAL_ROOTS or rel.suffix.lower() in _MEDIA_BINARY)


def _safe_info(root, name):
    rel = Path(name)
    if _protected(name):
        return None
    path = root
    try:
        for part in rel.parts[:-1]:
            path = path / part
            info = path.lstat()
            if (_special(info) or not stat.S_ISDIR(info.st_mode) or
                    os.path.lexists(path / ".git")):
                return None
        info = (root / rel).lstat()
        return info if stat.S_ISREG(info.st_mode) and not _special(info) else None
    except (FileNotFoundError, NotADirectoryError):
        return None


_STAT_FIELDS = ("st_dev", "st_ino", "st_nlink", "st_size", "st_mode", "st_mtime_ns", "st_ctime_ns")


def _require_stable(name, when, before, after):
    if after is None:
        raise RuntimeError("file changed " + when + ": " + name + " (path missing or no longer regular)")
    changed = [key for key in _STAT_FIELDS if getattr(before, key) != getattr(after, key)]
    if changed:
        raise RuntimeError("file changed " + when + ": " + name + " (" + ", ".join(changed) + ")")


def _read(root, name, info, text_only=False):
    path = root / name
    flags = (os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
             | getattr(os, "O_NONBLOCK", 0))
    with os.fdopen(os.open(str(path), flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        _require_stable(name, "before reading, path check", info, _safe_info(root, name))
        if not stat.S_ISREG(opened.st_mode) or _special(opened):
            raise RuntimeError("file changed before reading: " + name + " (non-regular handle)")
        # On Windows, path queries and handle queries can return different
        # ctime values for a stable file. Compare each API with itself.
        if text_only:
            first = stream.read(8192)
            data = first + stream.read() if is_text(first) else None
        else:
            data = stream.read()
        _require_stable(name, "while reading, handle check", opened, os.fstat(stream.fileno()))
        _require_stable(name, "while reading, path check", info, _safe_info(root, name))
    return data


def _attributes(root, names, cached=False):
    options = ["--cached"] if cached else []
    raw = _git(root, "check-attr", *options, "-z", "--stdin", "text", "eol", "linguist-vendored",
               data=b"\x00".join(names) + b"\x00")
    fields = raw.split(b"\x00")[:-1]
    attrs = {}
    for i in range(0, len(fields), 3):
        path, key, value = fields[i:i + 3]
        attrs.setdefault(path, {})[os.fsdecode(key)] = os.fsdecode(value)
    return attrs


def _excluded_attr(attr):
    return (attr["text"] == "unset" or attr["eol"] == "crlf" or
            attr["linguist-vendored"] not in ("false", "unset", "unspecified"))


def index_drift(root):
    """Inspect candidate staged blobs only, including plain text with bare CR."""
    candidates = {}
    for entry in _git(root, "ls-files", "--stage", "--eol", "-z").split(b"\0"):
        if not entry:
            continue
        meta, eol, name = entry.split(b"\t", 2)
        mode, oid, stage = meta.split()
        if (mode in (b"100644", b"100755") and stage == b"0"
                and eol.split()[0] in (b"i/crlf", b"i/mixed", b"i/-text")
                and not _protected(os.fsdecode(name))):
            candidates[name] = oid
    names = list(candidates)
    for offset in range(0, len(names), 512):
        batch = names[offset:offset + 512]
        attrs = _attributes(root, batch, cached=True)
        for name in batch:
            if _excluded_attr(attrs[name]):
                continue
            # Git calls some bare-CR text -text. Read the indexed object by ID,
            # avoiding colon-path and quoting ambiguities for arbitrary names.
            data = _git(root, "cat-file", "blob", os.fsdecode(candidates[name]))
            if b"\r" in data and is_text(data, attrs[name]):
                yield os.fsdecode(name)


def plan(root, exclude=(), on_error=None, on_progress=None):
    """Yield (relative name, old bytes, LF bytes, permissions) without writing.

    With on_error(name, reason), report per-file errors and inspect the rest.
    Repository-wide Git errors always raise. on_progress(done, total) reports
    the number of Git-visible paths checked, once per attributes batch.
    """
    root = Path(root).resolve()
    top = os.fsdecode(_git(root, "rev-parse", "--show-toplevel").rstrip(b"\r\n"))
    if not os.path.samefile(top, root):
        raise ValueError("--root must be the Git worktree root")
    # Index mode protects symlink placeholders on core.symlinks=false checkouts
    # and gitlinks, including when the local checkout is missing or was replaced.
    skip = {os.fsencode(p) for p in exclude}
    for entry in _git(root, "ls-files", "-v", "--stage", "-z").split(b"\x00"):
        if entry:
            meta, name = entry.split(b"\t", 1)
            flag, mode, _, stage = meta.split()
            if flag != b"H" or mode not in (b"100644", b"100755") or stage != b"0":
                skip.add(name)
    names = sorted(set(_git(root, "ls-files", "--cached", "--others", "--exclude-standard",
                            "-z").split(b"\x00")) - skip - {b""})
    if on_progress is not None:
        on_progress(0, len(names))
    for offset in range(0, len(names), 512):
        batch = names[offset:offset + 512]
        attrs = _attributes(root, batch)
        for raw in batch:
            attr = attrs[raw]
            if _excluded_attr(attr):
                continue
            name = os.fsdecode(raw)
            try:
                info = _safe_info(root, name)
                if info is None:
                    continue
                data = _read(root, name, info, text_only=True)
                if data is None or b"\r" not in data or not is_text(data, attr):
                    continue
                if info.st_nlink > 1:
                    raise RuntimeError("cannot replace a multiply linked file: " + name)
            except (OSError, RuntimeError, ValueError) as exc:
                if on_error is None:
                    raise
                on_error(name, str(exc))
                continue
            yield name, data, normalized(data), stat.S_IMODE(info.st_mode)
        if on_progress is not None:
            on_progress(offset + len(batch), len(names))


def replace_checked(root, name, old, new, mode):
    """Write a sibling and replace only after rechecking the original bytes and mode."""
    root = Path(root).resolve()
    path = root / name
    info = _safe_info(root, name)
    if info is None or stat.S_IMODE(info.st_mode) != mode:
        raise RuntimeError("file removed, moved or replaced: " + name)
    if info.st_nlink > 1:
        raise RuntimeError("cannot replace a multiply linked file: " + name)
    if not mode & 0o222:
        raise RuntimeError("read-only file: " + name)
    fd, tmp = tempfile.mkstemp(prefix=".jce-lf-", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(new)
        os.chmod(tmp, mode)
        if _read(root, name, info) != old:
            raise RuntimeError("file changed since the LF scan: " + name)
        _require_stable(name, "before replacement, path check", info, _safe_info(root, name))
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="list files with non-LF newlines (default)")
    mode.add_argument("--fix", action="store_true", help="normalize files in the worktree")
    parser.add_argument("--check-index", action="store_true",
                        help="also report staged text with CRLF or lone CR (read-only)")
    args = parser.parse_args(argv)
    if args.check_index and args.fix:
        parser.error("--check-index requires read-only mode")
    count = 0
    try:
        for name, old, new, permissions in plan(args.root):
            if args.fix:
                replace_checked(args.root, name, old, new, permissions)
            print(ascii(name) if not name.isprintable() else name)
            count += 1
        if args.check_index:
            for name in index_drift(args.root):
                print("index: " + (ascii(name) if not name.isprintable() else name))
                count += 1
    except (OSError, RuntimeError, ValueError) as exc:
        print("LF normalization failed: " + str(exc), file=sys.stderr)
        return 2
    print("LF {}: {} file(s)".format("fixed" if args.fix else "to normalize", count))
    return int(bool(count) and not args.fix)


if __name__ == "__main__":
    sys.exit(main())
