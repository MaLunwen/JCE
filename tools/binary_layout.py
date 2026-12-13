"""Partition artifact file bytes into disjoint ranges using on-disk format metadata."""
from __future__ import annotations

import hashlib
import mmap
import os
import re
from pathlib import Path
import struct
import zipfile
from io import BytesIO


def field(data, offset, fmt):
    if offset < 0 or offset + struct.calcsize(fmt) > len(data):
        raise ValueError("field extends beyond file")
    return struct.unpack_from(fmt, data, offset)


def inside(data, offset, size):
    if offset < 0 or size < 0 or offset + size > len(data):
        raise ValueError(f"range at {offset} with length {size} extends beyond file")


def name(raw):
    return bytes(raw).split(b"\0", 1)[0].decode("utf-8", errors="backslashreplace")


class Layout:
    def __init__(self, size, fmt):
        self.size = size
        self.format = fmt
        self.ranges = []
        self.memory_only = []
        self.segments = []
        self.target = {}

    def add(self, start, size, label, kind):
        if size:
            if start < 0 or size < 0 or start + size > self.size:
                raise ValueError(f"{label}: invalid on-disk range")
            self.ranges.append({"offset": start, "bytes": size, "name": label, "kind": kind})

    def finish(self):
        ranges = []
        pos = 0
        for row in sorted(self.ranges, key=lambda item: item["offset"]):
            start = row["offset"]
            if start < pos:
                raise ValueError(f"overlapping on-disk range for {row['name']}")
            if start > pos:
                ranges.append({"offset": pos, "bytes": start-pos, "name": "unclassified file bytes", "kind": "residual"})
            ranges.append(row)
            pos = start + row["bytes"]
        if pos < self.size:
            ranges.append({"offset": pos, "bytes": self.size-pos, "name": "unclassified file bytes", "kind": "residual"})
        return {"format": self.format, "target": self.target, "file_bytes": self.size, "ranges": ranges,
                "memory_only_sections": self.memory_only, "segments": self.segments}


def pe(data):
    header, = field(data, 60, "<I")
    if data[header:header+4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    machine, count = field(data, header+4, "<HH")
    optional_size, = field(data, header+20, "<H")
    optional = header+24
    magic, = field(data, optional, "<H")
    dirs = {0x10b:96, 0x20b:112}.get(magic)
    if not dirs or optional_size < dirs:
        raise ValueError("invalid PE optional header")
    first = optional + optional_size
    headers, = field(data, optional+60, "<I")
    if headers < first + 40*count:
        raise ValueError("PE headers exclude section table")
    out = Layout(len(data), "PE")
    out.target = {"machine_id": machine, "bits": 32 if magic == 0x10b else 64,
                  "machine": {0x14c:"x86", 0x8664:"x86_64", 0x1c4:"ARM", 0xaa64:"AArch64"}.get(machine, hex(machine))}
    out.add(0, headers, "PE headers and header alignment", "headers")
    for i in range(count):
        entry = first + 40*i
        label = name(data[entry:entry+8])
        virtual, rva, size, offset = field(data, entry+8, "<4I")
        out.segments.append({"name": label, "file_offset": offset, "file_bytes": size,
                             "relative_virtual_address": rva, "virtual_bytes": virtual})
        out.add(offset, size, label, "section")
        if virtual > size:
            out.memory_only.append({"name": label, "bytes": virtual-size})
    directories, = field(data, optional+dirs-4, "<I")
    if directories > 4 and optional_size >= dirs+40:
        cert_offset, cert_size = field(data, optional+dirs+32, "<II")
        out.add(cert_offset, cert_size, "certificate table", "signature")
    return out


def elf(data):
    bits, encoding = field(data, 4, "BB")
    if bits not in (1, 2) or encoding not in (1, 2):
        raise ValueError("invalid ELF class or byte order")
    end = "<" if encoding == 1 else ">"
    wide = bits == 2
    ph, sh, _, header_size, ph_size, ph_count, sh_size, sh_count, names_i = field(
        data, 32 if wide else 28, end+("QQI6H" if wide else "III6H"))
    if header_size < (64 if wide else 52):
        raise ValueError("short ELF header")
    fmt = end + ("IIQQQQIIQQ" if wide else "10I")
    def section(i):
        return field(data, sh+i*sh_size, fmt)
    if sh:
        if sh_size < struct.calcsize(fmt):
            raise ValueError("short ELF section header")
        first = section(0)
        sh_count = sh_count or first[5]
        names_i = first[6] if names_i == 0xffff else names_i
        ph_count = first[7] if ph_count == 0xffff else ph_count
        if names_i >= sh_count:
            raise ValueError("invalid ELF section-name table index")
    elif sh_count or names_i or ph_count == 0xffff:
        raise ValueError("missing ELF section table")
    out = Layout(len(data), "ELF")
    machine, = field(data, 18, end+"H")
    out.target = {"machine_id": machine, "bits": 64 if wide else 32, "endian": "little" if end == "<" else "big",
                  "machine": {3:"x86", 40:"ARM", 62:"x86_64", 183:"AArch64", 243:"RISC-V"}.get(machine, hex(machine))}
    out.add(0, header_size, "ELF header", "headers")
    out.add(ph, ph_size*ph_count, "program headers", "headers")
    out.add(sh, sh_size*sh_count, "section headers", "headers")
    program_types = {0:"NULL", 1:"LOAD", 2:"DYNAMIC", 3:"INTERP", 4:"NOTE", 5:"SHLIB",
                     6:"PHDR", 7:"TLS", 0x6474e550:"GNU_EH_FRAME", 0x6474e551:"GNU_STACK",
                     0x6474e552:"GNU_RELRO", 0x6474e553:"GNU_PROPERTY"}
    program_format = end+("II6Q" if wide else "8I")
    if ph_count and ph_size < struct.calcsize(program_format):
        raise ValueError("short ELF program header")
    for i in range(ph_count):
        row = field(data, ph+i*ph_size, program_format)
        if wide:
            typ, flags, offset, va, _, file_bytes, memory_bytes, align = row
        else:
            typ, offset, va, _, file_bytes, memory_bytes, flags, align = row
        if file_bytes:
            inside(data, offset, file_bytes)
        out.segments.append({"name": program_types.get(typ, hex(typ)), "file_offset": offset,
                             "file_bytes": file_bytes, "virtual_address": va, "memory_bytes": memory_bytes,
                             "flags": flags, "alignment": align})
    names = b""
    if names_i:
        _, _, _, _, offset, length, *_ = section(names_i)
        inside(data, offset, length)
        names = data[offset:offset+length]
    for i in range(1, sh_count):
        idx, typ, _, _, offset, length, *_ = section(i)
        label = f"section {i}"
        if names:
            stop = names.find(b"\0", idx)
            if stop < 0:
                raise ValueError("invalid ELF section name offset")
            label = name(names[idx:stop]) or label
        if typ == 8:  # SHT_NOBITS carries memory only
            if length:
                out.memory_only.append({"name": label, "bytes": length})
        elif typ != 0:
            out.add(offset, length, label, "section")
    return out


_MACH = {b"\xfe\xed\xfa\xce": (">", False), b"\xce\xfa\xed\xfe": ("<", False),
         b"\xfe\xed\xfa\xcf": (">", True), b"\xcf\xfa\xed\xfe": ("<", True)}
_FAT = {b"\xca\xfe\xba\xbe": (">", False), b"\xbe\xba\xfe\xca": ("<", False),
        b"\xca\xfe\xba\xbf": (">", True), b"\xbf\xba\xfe\xca": ("<", True)}


def mach(data):
    end, wide = _MACH[data[:4]]
    header = 32 if wide else 28
    count, cmd_bytes = field(data, 16, end+"II")
    inside(data, header, cmd_bytes)
    out = Layout(len(data), "Mach-O")
    machine, subtype = field(data, 4, end+"II")
    out.target = {"cpu_type": machine, "cpu_subtype": subtype, "bits": 64 if wide else 32,
                  "machine": {7:"x86", 0x1000007:"x86_64", 12:"ARM", 0x100000c:"AArch64"}.get(machine, hex(machine))}
    out.add(0, header+cmd_bytes, "Mach header and load commands", "headers")
    pos = header
    for _ in range(count):
        cmd, length = field(data, pos, end+"II")
        if length < 8 or pos + length > header + cmd_bytes:
            raise ValueError("invalid Mach-O load command length")
        if cmd in (1, 0x19):
            seg64 = cmd == 0x19
            prefix, stride = (72, 80) if seg64 else (56, 68)
            if length < prefix:
                raise ValueError("short Mach-O segment command")
            seg = name(data[pos+8:pos+24])
            nsect, = field(data, pos+prefix-8, end+"I")
            if prefix+nsect*stride > length:
                raise ValueError("invalid Mach-O section count")
            fileoff, filesize = field(data, pos+(40 if seg64 else 32), end+("QQ" if seg64 else "II"))
            virtual, mem = field(data, pos+24, end+("QQ" if seg64 else "II"))
            if filesize:
                inside(data, fileoff, filesize)
            out.segments.append({"name": seg, "file_offset": fileoff, "file_bytes": filesize,
                                 "virtual_address": virtual, "memory_bytes": mem})
            if seg == "__LINKEDIT" and not nsect:
                out.add(fileoff, filesize, seg, "linkedit")
            for j in range(nsect):
                sec = pos+prefix+j*stride
                label = name(data[sec+16:sec+32])+","+name(data[sec:sec+16])
                sz, offset = field(data, sec+(40 if seg64 else 36), end+("QI" if seg64 else "II"))
                flags, = field(data, sec+(64 if seg64 else 56), end+"I")
                if flags & 0xff in (1, 0xc, 0x12):  # S_ZEROFILL, GB_ZEROFILL, THREAD_LOCAL_ZEROFILL
                    if sz:
                        out.memory_only.append({"name": label, "bytes": sz})
                else:
                    out.add(offset, sz, label, "section")
        pos += length
    return out


def universal(data):
    end, wide = _FAT[data[:4]]
    count, = field(data, 4, end+"I")
    header = 32 if wide else 20
    out = Layout(len(data), "Mach-O universal")
    out.add(0, 8+header*count, "universal header and slice table", "headers")
    for i in range(count):
        cpu, subtype, offset, length = field(data, 8+i*header, end+("IIQQ" if wide else "4I"))
        inside(data, offset, length)
        with memoryview(data)[offset:offset+length] as payload:
            if bytes(payload[:4]) in _MACH:
                layout = mach(payload)
            elif bytes(payload[:8]) == b"!<arch>\n":
                layout = archive(payload)
            else:
                raise ValueError("unrecognized universal Mach-O slice header")
            details = layout.finish()
        out.add(offset, length, f"CPU 0x{cpu:x} subtype 0x{subtype:x}", "architecture slice")
        out.ranges[-1]["slice_layout"] = details
    return out


def varuint(data, pos, end):
    value = 0
    for i in range(5):
        if pos >= end:
            break
        b = data[pos]
        pos += 1
        if i == 4 and b > 15:
            break
        value |= (b & 0x7f) << (7*i)
        if b < 128:
            return value, pos
    raise ValueError("invalid WebAssembly u32 encoding")


def wasm(data):
    out = Layout(len(data), "WebAssembly")
    out.add(0, 8, "module header", "headers")
    if data[4:8] != b"\1\0\0\0":
        raise ValueError("unsupported WebAssembly version")
    names = ("custom", "type", "import", "function", "table", "memory", "global",
             "export", "start", "element", "code", "data", "data count", "tag")
    pos = 8
    while pos < len(data):
        ident = data[pos]
        length, body = varuint(data, pos+1, len(data))
        inside(data, body, length)
        label = names[ident] if ident < len(names) else f"section {ident}"
        if ident == 0:
            n, at = varuint(data, body, body+length)
            if at+n > body+length:
                raise ValueError("truncated WebAssembly custom section name")
            label = "custom: "+name(data[at:at+n])
        out.add(pos, body+length-pos, label, "section (including framing)")
        pos = body+length
    return out


_AR_NAME_END = re.compile(rb"/\n|\0")


def archive(data):
    out = Layout(len(data), "ar")
    out.add(0, 8, "archive magic", "headers")
    strings = b""
    pos = 8
    while pos < len(data):
        inside(data, pos, 60)
        if data[pos+58:pos+60] != b"`\n":
            raise ValueError("invalid archive member header")
        size = int(bytes(data[pos+48:pos+58]).strip())
        body = pos+60
        inside(data, body, size)
        label = name(data[pos:pos+16]).rstrip()
        label_bytes = 0
        if label.startswith("#1/"):
            label_bytes = int(label[3:])
            if not 0 <= label_bytes <= size:
                raise ValueError("invalid BSD archive name length")
            label = name(data[body:body+label_bytes])
        elif label.startswith("/") and label[1:].isdigit():
            idx = int(label[1:])
            if idx >= len(strings):
                raise ValueError("invalid archive long-name offset")
            # GNU archives terminate names with / and LF, COFF libraries use NUL.
            end = _AR_NAME_END.search(strings, idx)
            if end is None:
                raise ValueError("unterminated archive long name")
            label = name(strings[idx:end.start()])
        elif label == "//":
            strings = bytes(data[body:body+size])
        elif label != "/":
            label = label.rstrip("/")
        out.add(pos, 60+label_bytes, "member header/name", "headers")
        kind = "archive index/names" if label in ("/", "//", "/SYM64") or label.startswith("__.SYMDEF") else "member"
        out.add(body+label_bytes, size-label_bytes, label, kind)
        pos = body+size
        if pos % 2:
            out.add(pos, 1, "member alignment", "padding")
            pos += 1
    return out


def zip_layout(data):
    # Entries use physical offsets and compressed lengths from the end directory.
    # No entry is extracted, inflated or treated as a second copy of its bytes.
    stream = data if hasattr(data, "seek") else BytesIO(data)
    out = Layout(len(data), "ZIP")
    with zipfile.ZipFile(stream) as z:
        for item in z.infolist():
            pos = item.header_offset
            if data[pos:pos+4] != b"PK\3\4":
                raise ValueError("bad ZIP local header")
            names, extra = field(data, pos+26, "<HH")
            hdr = 30+names+extra
            out.add(pos, hdr, "local header", "headers")
            out.add(pos+hdr, item.compress_size, item.filename, "stored payload")
        out.add(z.start_dir, len(data)-z.start_dir, "central directory and end records", "directory")
    return out


def jpak(data):
    # Layout authority: engine/src/resource/jce_archive_format.h. Dictionary
    # payload precedes the packed entries. Compressed/secure indices can stay
    # opaque; the project packer's verified BOM has a separate per-entry view.
    version, = field(data, 4, "<I")
    if version != 1:
        out = Layout(len(data), f"JPAK v{version}")
        out.add(0, len(data), "archive (unparsed version)", "unclassified")
        return out
    flags, count, index, stored, original = field(data, 8, "<IIQQQ")
    dictionaries, = field(data, 56, "<H")
    out = Layout(len(data), "JPAK v1")
    table = 64 + 16*dictionaries
    logical = len(data) - (32 if flags & 32 else 0)
    if index < table or original != count*32 or index+stored > logical:
        raise ValueError("invalid JPAK index bounds")
    out.add(0, 64, "header", "headers")
    out.add(64, table-64, "dictionary table", "headers")
    pos = table
    spans = sorted(field(data, 64+i*16, "<QII") for i in range(dictionaries))
    for offset, size, tag in spans:
        if offset < pos or offset+size > index:
            raise ValueError("invalid JPAK dictionary extent")
        out.add(pos, offset-pos, "data and alignment", "data")
        out.add(offset, size, f"dictionary {tag:#010x}", "dictionary")
        pos = offset+size
    out.add(pos, index-pos, "data and alignment", "data")
    out.add(index, stored, "stored index", "index")
    if flags & 2:
        out.add(index+stored, logical-index-stored, "debug path table and tail", "paths")
    out.add(logical, len(data)-logical, "authentication tag", "authentication")
    return out


def analyze(data, suffix=""):
    prefix = data[:8]
    if prefix.startswith(b"MZ"):
        layout = pe(data)
    elif prefix.startswith(b"\x7fELF"):
        layout = elf(data)
    elif prefix[:4] in _MACH:
        layout = mach(data)
    elif prefix[:4] == b"\xca\xfe\xba\xbe" and suffix == ".class":
        layout = Layout(len(data), "Java class")
        layout.add(0, len(data), "class bytes", "unclassified")
    elif prefix[:4] in _FAT:
        layout = universal(data)
    elif prefix.startswith(b"\0asm"):
        layout = wasm(data)
    elif prefix.startswith((b"PK\3\4", b"PK\5\6")):
        layout = zip_layout(data)
    elif prefix.startswith(b"JPAK") and len(data) >= 8:
        layout = jpak(data)
    elif prefix == b"!<arch>\n":
        layout = archive(data)
    else:
        layout = Layout(len(data), "thin archive" if prefix == b"!<thin>\n" else "opaque")
        layout.add(0, len(data), "file content", "unclassified")
    return layout.finish()


def inspect_file(path: Path, *, keep_layout_error=False):
    """Read a stable file and compute SHA-256 on the bytes represented by its ranges."""
    with path.open("rb") as stream:
        before = os.fstat(stream.fileno())
        if before.st_size:
            with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
                try:
                    report = analyze(data, path.suffix.lower())
                except (ValueError, struct.error, zipfile.BadZipFile, NotImplementedError) as error:
                    if not keep_layout_error:
                        raise
                    layout = Layout(len(data), "unclassified")
                    layout.add(0, len(data), "layout unavailable", "unclassified")
                    report = layout.finish()
                    report["layout_error"] = str(error)
            # Touch payloads sequentially through a fixed buffer. Pages mapped
            # solely for headers never accumulate as a full-image RSS charge.
            hasher = hashlib.sha256()
            stream.seek(0)
            while block := stream.read(1024 * 1024):
                hasher.update(block)
            report["sha256"] = hasher.hexdigest()
        else:
            report = analyze(b"")
            report["sha256"] = hashlib.sha256(b"").hexdigest()
        after = os.fstat(stream.fileno())
        if (before.st_size, before.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
            raise ValueError("file changed during measurement")
        return report
