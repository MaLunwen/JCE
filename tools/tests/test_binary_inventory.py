"""Stored-file inventory, alias, sparse-memory, sidecar and map regression controls."""
from pathlib import Path
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import struct
import tempfile
import unittest
import zipfile

from tools.binary_layout import analyze
from tools.gen_binsize_report import main, map_attribution, parse_map


class BinaryInventoryTests(unittest.TestCase):
    def checked(self, raw):
        result = analyze(raw)
        cursor = 0
        for row in result["ranges"]:
            self.assertEqual(row["offset"], cursor)
            cursor += row["bytes"]
        self.assertEqual(cursor, len(raw))
        return result

    def test_pe_raw_bounds_and_virtual_tail(self):
        raw = bytearray(512+512+9)
        raw[:2] = b"MZ"
        struct.pack_into("<I", raw, 60, 64)
        raw[64:68] = b"PE\0\0"
        struct.pack_into("<H", raw, 70, 1)
        struct.pack_into("<H", raw, 84, 224)
        struct.pack_into("<H", raw, 88, 0x10b)
        struct.pack_into("<I", raw, 148, 512)
        raw[312:320] = b".data\0\0\0"
        struct.pack_into("<4I", raw, 320, 4096, 8192, 512, 512)
        f = self.checked(bytes(raw))
        self.assertEqual([r["bytes"] for r in f["ranges"]], [512,512,9])
        self.assertEqual(f["memory_only_sections"], [{"name":".data","bytes":3584}])
        with self.assertRaises(ValueError):
            analyze(bytes(raw[:520]))

    def test_wasm_framing_and_bad_length(self):
        f = self.checked(b"\0asm\1\0\0\0\0\5\3xyz\0\1\1\0")
        self.assertEqual([(r["name"],r["bytes"]) for r in f["ranges"]],
                         [("module header",8),("custom: xyz",7),("type",3)])
        with self.assertRaises(ValueError):
            analyze(b"\0asm\1\0\0\0\1\x80")

    def test_zip_stored_payload_and_headers(self):
        archive = io.BytesIO()
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("资料/level.bin",bytes(2000))
            z.writestr("other.txt","example")
        f = self.checked(archive.getvalue())
        lengths = [r["bytes"] for r in f["ranges"] if r["kind"]=="stored payload"]
        with zipfile.ZipFile(archive) as z:
            self.assertEqual(lengths, [i.compress_size for i in z.infolist()])
        self.assertLess(sum(lengths), 2000)

    def test_universal_static_archive_contains_gnu_long_members(self):
        def member(name, payload):
            header = f"{name:<16}{0:<12}{0:<6}{0:<6}{0:<8}{len(payload):<10}" + "`\n"
            return header.encode() + payload + (b"\n" if len(payload) % 2 else b"")
        names = b"long-darwin-object-name.o/\n"
        archive = b"!<arch>\n" + member("//", names) + member("/0", b"test")
        data = struct.pack(">7I", 0xcafebabe, 1, 0x1000007, 3, 32, len(archive), 2)
        report = self.checked(data + b"\0"*4 + archive)
        sl = next(s for s in report["ranges"] if s["kind"] == "architecture slice")
        self.assertEqual(sl["slice_layout"]["format"], "ar")
        self.assertEqual(sum(r["bytes"] for r in sl["slice_layout"]["ranges"]), len(archive))
        self.assertIn("long-darwin-object-name.o", [r["name"] for r in sl["slice_layout"]["ranges"]])

    def test_map_excludes_discarded_inputs_after_large_preamble(self):
        s = "Discarded input sections\n .text.gone  0x0 0x777 libX.a(gone.o)\n"+("comment\n"*1400)
        s += "Linker script and memory map\n .text.real 0x40400 0x41 /a/libY.a(kept.o)\n"
        records = parse_map(s)
        self.assertEqual([(r.lib,r.object,r.size) for r in records], [("libY.a","kept.o",65)])

    def test_msvc_aliases_and_lib_with_two_symbol_flags(self):
        m = "Preferred load address is 000140000\n 0001:00000000 00000020H .text CODE\nPublics by Value\n"
        m += " 0001:00000000 first 00001401000 f i C:\\with spaces\\a.lib:first.obj\n"
        m += " 0001:00000000 alias 00001401000 f C:\\with spaces\\b.lib:second.obj\n"
        m += " 0001:00000004 single 00001401004 f i libC:third.obj\n"
        ag = map_attribution(m)
        self.assertEqual(ag["mapped"]["total"],32)
        self.assertEqual([(s["name"],s["size"]) for s in ag["symbols"]], [("(aliased symbols)",4),("single",28)])
        self.assertEqual(ag["symbols"][1]["library"],"libC")

    def test_apple_map_keeps_live_symbols_only(self):
        text = ("# Path: app\n# Object files:\n[  2] /lib/liba.a(foo.o)\n# Sections:\n"
                "0x1234 0x10 __TEXT __text\n# Symbols:\n0x1234 0x10 [  2] _live\n"
                "# Dead Stripped Symbols:\n0x1255 0x99 [  2] _dead\n")
        report=map_attribution(text)
        self.assertEqual(report["format"],"ld64")
        self.assertEqual([s["name"] for s in report["symbols"]], ["_live"])
        self.assertEqual(report["mapped"]["objects"][0]["lib"],"liba.a")

    def test_repeated_roots_output_exclusion_and_comparison(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            root=Path(tmp);file=root/"data.bin";report=root/"current.json";base=root/"baseline.json"
            file.write_bytes(b"abc")
            def run(*extra):
                return main(["--inventory",str(root),str(file),"--root",str(root),"--json",str(report),*extra])
            run("--link-map",str(file)+"="+str(root/"missing.map"))
            snap=json.loads(report.read_bytes())
            self.assertEqual(snap["total_file_bytes"],3)
            self.assertEqual(snap["files"][0]["link_map"]["status"],"unavailable")
            base.write_bytes(report.read_bytes())
            file.write_bytes(b"abcd")
            run("--compare",str(base))
            changed=json.loads(report.read_bytes())
            self.assertEqual(changed["total_file_bytes"],4)
            self.assertEqual(changed["comparison"]["total_delta"],1)
            self.assertEqual(changed["comparison"]["files"][0]["range_deltas"][0]["delta"],1)
            # On malformed binary, preserve the last usable report.
            file.write_bytes(b"MZ\0")
            with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
                run("--compare",str(base))
            self.assertEqual(json.loads(report.read_bytes()),changed)


if __name__ == "__main__":
    unittest.main()
