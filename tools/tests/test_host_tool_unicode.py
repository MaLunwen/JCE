"""UTF-8 host-tool closure; optional real binaries via JCE_HOST_TOOLS_TEST_DIR."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import unittest
import uuid
import wave
import zlib

ROOT = Path(__file__).resolve().parents[2]


class SourceContracts(unittest.TestCase):
    def test_shared_entry_and_utf8_streams(self):
        for name in ("jce_pak", "jce_cook", "jce_bin2obj"):
            source = (ROOT/"tools"/(name+".c")).read_text()
            self.assertIn("int jce_tool_main(", source)
            for invalid in ("FindFirstFileA", "opendir(", "FILE *f = fopen(", "SDL3/"):
                self.assertNotIn(invalid, source)
        pak = (ROOT/"tools/jce_pak.c").read_text()
        self.assertIn("jce_fs_host_write_all_atomic", pak)
        self.assertIn("if (same) return;", pak)
        self.assertIn("jce_tool_fread(hdr, 1, JARC_HEADER_SIZE", pak)
        io = (ROOT/"tools/cli/jce_tool_io_sdl.c").read_text()
        self.assertIn("count > SIZE_MAX / size", io)
        self.assertNotIn("windows.h", io)


class NativeUnicodeControls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        supplied = os.environ.get("JCE_HOST_TOOLS_TEST_DIR")
        if not supplied:
            raise unittest.SkipTest("explicit host-tool directory required for native evidence")
        cls.tools = Path(supplied).resolve()
        cls.root = ROOT/"build/tests/host-tool-unicode"/uuid.uuid4().hex[:12]
        cls.root.mkdir(parents=True)
        cls.records = []
        cls.identities = {}
        cls.executables = {}
        for name in ("jce_pak", "jce_cook", "jce_bin2obj"):
            path = cls.tools/(name+(".exe" if os.name == "nt" else ""))
            if name == "jce_pak" and os.environ.get("JCE_PAK_SUFFIX_TEST_EXE"):
                path = Path(os.environ["JCE_PAK_SUFFIX_TEST_EXE"]).resolve()
            if not path.is_file():
                raise RuntimeError("missing explicit host tool: " + str(path))
            cls.executables[name] = path
            cls.identities[name] = hashlib.sha256(path.read_bytes()).hexdigest()

    @classmethod
    def tearDownClass(cls):
        (cls.root/"result.json").write_text(json.dumps({"identities": cls.identities,
            "commands": cls.records, "scope": "real CPU host-tool UTF-8 I/O, no GPU or SDK refresh"},
            indent=2, ensure_ascii=False)+"\n", encoding="utf-8", newline="\n")
        print("Unicode evidence:", cls.root/"result.json", flush=True)

    def run_tool(self, name, *args, success=True, expected_exit=None):
        exe = self.executables[name]
        self.assertEqual(hashlib.sha256(exe.read_bytes()).hexdigest(), self.identities[name])
        command = [str(exe), *map(str, args)]
        result = subprocess.run(command, capture_output=True, timeout=120)
        index = len(self.records)
        for stream in ("stdout", "stderr"):
            (self.root/(str(index)+"."+stream+".log")).write_bytes(getattr(result, stream))
        self.records.append({"command": command, "returncode": result.returncode,
            "expected_success": success, "expected_exit": expected_exit})
        if expected_exit is not None:
            self.assertEqual(result.returncode, expected_exit,
                result.stderr.decode("utf-8", "replace"))
        elif success:
            self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        else:
            self.assertNotEqual(result.returncode, 0)
        return result

    def suffix_pack_fixture(self, label, suffixes):
        directory = self.root/("suffix-"+label)
        resources = directory/"resources"
        (resources/"shaders").mkdir(parents=True)
        for name in ("keep.txt", "shaders/fs_grass_shadow_dx11.bin",
                     "shaders/case_only_dx11.BIN",
                     "shaders/prefix"+"x"*27+".bin", "shaders/"+"界"*10+"x"):
            (resources/name).write_bytes(name.encode("utf-8"))
        outputs = tuple(directory/name for name in
            ("packed.pak", "embedded.h", "assets.cmake", "bom.json"))
        options = ["--resource-dir", resources, "--pak-file", outputs[0],
            "--header-file", outputs[1], "--manifest-file", outputs[2],
            "--json", outputs[3], "--quiet"]
        for suffix in suffixes:
            options.extend(("--exclude-suffix", suffix))
        return options, outputs

    def test_pak_exclude_suffix_accepts_boundary_values(self):
        # The last accepted suffix must apply; ASCII and UTF-8 limits are bytes.
        cases = (
            ("ordinary", ["_dx11.bin"], "shaders/fs_grass_shadow_dx11.bin"),
            ("31-bytes", ["x"*27+".bin"], "shaders/prefix"+"x"*27+".bin"),
            ("31-utf8-bytes", ["界"*10+"x"], "shaders/"+"界"*10+"x"),
            ("16-values", [".unused"+str(i) for i in range(15)]+["_dx11.bin"],
             "shaders/fs_grass_shadow_dx11.bin"),
            ("empty-value", [""], None),
        )
        expected = {"keep.txt", "shaders/fs_grass_shadow_dx11.bin",
            "shaders/case_only_dx11.bin", "shaders/prefix"+"x"*27+".bin",
            "shaders/"+"界"*10+"x"}
        for label, suffixes, excluded in cases:
            with self.subTest(label=label):
                options, outputs = self.suffix_pack_fixture(label, suffixes)
                self.run_tool("jce_pak", *options)
                bom = json.loads(outputs[3].read_text(encoding="utf-8"))
                retained = expected-{excluded} if excluded else expected
                self.assertEqual({entry["path"] for entry in bom["entries"]}, retained)
                self.assertTrue(bom["sources_verified"])
                self.assertTrue(bom["totals"]["verify_ran"])
                self.assertEqual(bom["totals"]["verified_count"], len(retained))
                self.assertEqual(bom["totals"]["corrupt_count"], 0)
                self.assertEqual(bom["totals"]["skipped_count"], 0)

    def test_pak_exclude_suffix_rejects_oversize_value(self):
        for label, suffix in (("32-bytes", "shaders/fs_grass_shadow_dx11.bin"),
                              ("32-utf8-bytes", "界"*10+"xx")):
            with self.subTest(label=label):
                self.assertEqual(len(suffix.encode("utf-8")), 32)
                options, outputs = self.suffix_pack_fixture(label, [suffix])
                result = self.run_tool("jce_pak", *options, success=False, expected_exit=1)
                diagnostic = result.stderr.decode("utf-8", "replace")
                self.assertIn("--exclude-suffix", diagnostic)
                self.assertIn("32 bytes", diagnostic)
                self.assertIn("maximum 31 bytes", diagnostic)
                for output in outputs:
                    self.assertFalse(output.exists(), str(output))

    def test_pak_exclude_suffix_rejects_excess_values(self):
        suffixes = [".unused"+str(i) for i in range(16)]+["fs_grass_shadow_dx11.bin"]
        options, outputs = self.suffix_pack_fixture("17-values", suffixes)
        before = {}
        for output in outputs:
            output.write_bytes(b"prior output must survive argument refusal")
            before[output] = (output.read_bytes(), output.stat().st_mtime_ns)
        result = self.run_tool("jce_pak", *options, success=False, expected_exit=1)
        self.assertIn("--exclude-suffix accepts at most 16 values",
            result.stderr.decode("utf-8", "replace"))
        for output in outputs:
            self.assertEqual((output.read_bytes(), output.stat().st_mtime_ns), before[output])

    def test_cook_pack_inspect_incremental_closed_loop(self):
        project = self.root/"项目 Ω 空格"
        raw, cooked = project/"原始 资源", project/"烘焙 输出"
        raw.mkdir(parents=True)
        audio = raw/"音效 你好.wav"
        with wave.open(str(audio), "wb") as stream:
            stream.setnchannels(1); stream.setsampwidth(2); stream.setframerate(8000)
            stream.writeframes(struct.pack("<h", 1000)*256)
        single = project/"单音效.jceasset"
        self.run_tool("jce_cook", audio, single, "--platform", "windows")
        self.assertEqual(single.read_bytes()[:4], b"JCEA")
        self.run_tool("jce_cook", "--batch", raw, cooked, "--platform", "windows")
        self.assertTrue(any(p.is_file() for p in cooked.rglob("*")))
        archive, header, manifest, obj = [project/name for name in
            ("归档.pak", "嵌入.h", "清单.cmake", "归档.obj")]
        options = ("--resource-dir", cooked, "--pak-file", archive,
            "--header-file", header, "--manifest-file", manifest,
            "--obj-file", obj, "--obj-format", "coff", "--obj-arch", "x64")
        self.run_tool("jce_pak", *options)
        files = (archive, header, manifest, obj)
        before = {str(p): (hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns)
                  for p in files}
        self.run_tool("jce_pak", *options)
        for p in files:
            self.assertEqual((hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns), before[str(p)])
        bom = project/"校验 清单.json"
        self.run_tool("jce_pak", "--inspect", archive, "--verify", "--json", bom)
        self.assertIsInstance(json.loads(bom.read_text()), dict)
        self.assertIn(archive.read_bytes(), obj.read_bytes())

    def test_unicode_texture_and_terrain_inputs(self):
        directory = self.root/"图像 你好"
        directory.mkdir()
        image = directory/"高度 Ω.png"
        def chunk(kind, data):
            return struct.pack(">I", len(data))+kind+data+struct.pack(">I", zlib.crc32(kind+data)&0xffffffff)
        # Real grayscale PNG keeps the fixture independent of external assets.
        header = struct.pack(">IIBBBBB", 17, 17, 8, 0, 0, 0, 0)
        rows = b"".join(b"\0"+bytes(range(17)) for _ in range(17))
        image.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR", header)+
            chunk(b"IDAT", zlib.compress(rows))+chunk(b"IEND", b""))
        texture = directory/"纹理.jceasset"
        self.run_tool("jce_cook", image, texture, "--rgba8")
        self.assertEqual(texture.read_bytes()[:4], b"JCEA")
        terrain = directory/"地形.terrain.json"
        self.run_tool("jce_cook", "--terrain", image, "--out", terrain, "--verts", "16")
        self.assertIsInstance(json.loads(terrain.read_text()), dict)
        tiled = directory/"平铺.jter"
        self.run_tool("jce_cook", "--terrain", image, "--tiled", "--tile", "8", "--out", tiled)
        self.assertGreater(tiled.stat().st_size, 0)

    def test_model_conversion_and_corrupt_input(self):
        directory = self.root/"模型 Ω"
        directory.mkdir()
        source = directory/"三角形 你好.obj"
        source.write_text("v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1\n",
                          encoding="utf-8", newline="\n")
        output = directory/"转换.glb"
        self.run_tool("jce_cook", "--convert-model", source, "--out", output)
        data = output.read_bytes()
        self.assertEqual(struct.unpack_from("<4sII", data), (b"glTF", 2, len(data)))
        length, kind = struct.unpack_from("<II", data, 12)
        self.assertEqual(kind, 0x4e4f534a)
        document = json.loads(data[20:20+length])
        self.assertEqual(document["asset"]["version"], "2.0")
        primitives = [primitive for mesh in document["meshes"] for primitive in mesh["primitives"]]
        self.assertEqual(len(primitives), 1)
        primitive = primitives[0]
        self.assertEqual(primitive.get("mode", 4), 4)
        self.assertEqual(document["accessors"][primitive["attributes"]["POSITION"]]["count"], 3)
        self.assertEqual(document["accessors"][primitive["indices"]]["count"], 3)
        binary_offset = 20+length
        binary_length, binary_kind = struct.unpack_from("<II", data, binary_offset)
        self.assertEqual(binary_kind, 0x004e4942)
        self.assertGreater(binary_length, 0)
        self.assertEqual(binary_offset+8+binary_length, len(data))
        broken = directory/"损坏.obj"
        broken.write_bytes(b"not a model\x00")
        rejected = directory/"不得生成.glb"
        self.run_tool("jce_cook", "--convert-model", broken, "--out", rejected, success=False)
        self.assertFalse(rejected.exists())

    def test_glb_conversion_preserves_static_channels(self):
        directory = self.root/"模型 UV"
        directory.mkdir()
        positions = ((0, 0, 0), (1, 0, 0), (0, 1, 0))
        uvs = ((.125, .25), (.875, .25), (.125, .875))
        vertices = b"".join(struct.pack("<3f", *p) for p in positions)
        coordinates = b"".join(struct.pack("<2f", *uv) for uv in uvs)
        secondary = ((.25, .75), (.75, .625), (.375, .5))
        tertiary = ((.625, .875), (.375, .125), (.125, .375))
        colors = ((.25, .5, .75, 1), (1, .75, .5, .25), (.125, 0, .875, .75))
        optional_channels = (("TEXCOORD_1", secondary, 2), ("TEXCOORD_2", tertiary, 2),
                             ("COLOR_0", colors, 4))

        def chunk(kind, payload):
            return struct.pack(">I", len(payload)) + kind + payload + struct.pack(
                ">I", zlib.crc32(kind + payload) & 0xffffffff)

        # Two contrasting rows make V orientation meaningful.
        png = (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 2, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"\0\xff\0\0\0\0\0\xff"))
            + chunk(b"IEND", b""))

        def write_source(path, textured, extended):
            material = {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}
            views = [
                {"buffer": 0, "byteOffset": 0, "byteLength": len(vertices)},
                {"buffer": 0, "byteOffset": len(vertices), "byteLength": len(coordinates)},
            ]
            primitive = {"attributes": {"POSITION": 0, "TEXCOORD_0": 1}}
            binary = vertices + coordinates
            document = {
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": [0]}],
                "nodes": [{"mesh": 0}],
                "meshes": [{"primitives": [primitive]}],
                "accessors": [
                    {"bufferView": 0, "componentType": 5126, "type": "VEC3",
                     "count": 3, "min": [0, 0, 0], "max": [1, 1, 0]},
                    {"bufferView": 1, "componentType": 5126, "type": "VEC2", "count": 3},
                ],
                "bufferViews": views,
            }
            if extended:
                for name, values, components in optional_channels:
                    packed = b"".join(struct.pack(f"<{components}f", *value) for value in values)
                    primitive["attributes"][name] = len(document["accessors"])
                    document["accessors"].append({"bufferView": len(views), "componentType": 5126,
                                                  "type": f"VEC{components}", "count": 3})
                    views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(packed)})
                    binary += packed
            if textured:
                primitive["material"] = 0
                image_view = len(views)
                views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(png)})
                document.update(materials=[material], textures=[{"source": 0}],
                                images=[{"bufferView": image_view, "mimeType": "image/png"}])
                binary += png
            document["buffers"] = [{"byteLength": len(binary)}]
            encoded = json.dumps(document, separators=(",", ":")).encode("utf-8")
            encoded += b" " * (-len(encoded) % 4)
            binary += b"\0" * (-len(binary) % 4)
            path.write_bytes(struct.pack("<4sII", b"glTF", 2, 28 + len(encoded) + len(binary))
                + struct.pack("<I4s", len(encoded), b"JSON") + encoded
                + struct.pack("<I4s", len(binary), b"BIN\0") + binary)

        cases = (("内嵌纹理", True, True), ("扩展布局", False, True), ("普通网格", False, False))
        for label, textured, extended in cases:
            with self.subTest(textured=textured, extended=extended):
                source, output = directory/(label+".glb"), directory/(label+" 输出.glb")
                write_source(source, textured, extended)
                self.run_tool("jce_cook", "--convert-model", source, "--out", output)
                data = output.read_bytes()
                length, kind = struct.unpack_from("<I4s", data, 12)
                self.assertEqual(kind, b"JSON")
                document = json.loads(data[20:20+length])
                self.assertEqual(bool(document.get("images")), textured)
                primitive = document["meshes"][0]["primitives"][0]

                def read(name, components):
                    accessor = document["accessors"][primitive["attributes"][name]]
                    view = document["bufferViews"][accessor["bufferView"]]
                    offset = 28 + length + view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
                    stride = view.get("byteStride", components * 4)
                    return [struct.unpack_from("<%df" % components, data, offset + i * stride)
                            for i in range(accessor["count"])]

                actual_positions = read("POSITION", 3)
                self.assertEqual(dict(zip(actual_positions, read("TEXCOORD_0", 2))),
                                 dict(zip(positions, uvs)))
                for name, values, components in optional_channels:
                    if extended:
                        self.assertIn(name, primitive["attributes"])
                        self.assertEqual(dict(zip(actual_positions, read(name, components))),
                                         dict(zip(positions, values)))
                    else:
                        self.assertNotIn(name, primitive["attributes"])

    def test_binary_architectures_and_asm(self):
        directory = self.root/"二进制 Ω"
        directory.mkdir()
        source = directory/"输入 你好.bin"; payload = bytes(range(37)); source.write_bytes(payload)
        for arch, machine, width in (("x86", 0x14c, 4), ("x64", 0x8664, 8),
                                     ("arm", 0x1c4, 4), ("arm64", 0xaa64, 8)):
            output = directory/("输出 "+arch+".obj")
            self.run_tool("jce_bin2obj", "--input", source, "--output", output,
                "--symbol", "assets_pak_data", "--format", "coff", "--arch", arch)
            data = output.read_bytes()
            self.assertEqual(struct.unpack_from("<H", data)[0], machine)
            self.assertEqual(data[60:97], payload)
            offset = (len(payload)+width-1)&~(width-1)
            self.assertEqual(int.from_bytes(data[60+offset:60+offset+width], "little"), len(payload))
        asm = directory/"输出 汇编.S"
        self.run_tool("jce_bin2obj", "--input", source, "--output", asm,
            "--symbol", "assets_pak_data", "--format", "asm")
        self.assertIn(source.name, asm.read_text())

    def test_failure_controls_do_not_fabricate_outputs(self):
        missing = self.root/"不存在 你好.bin"; output = self.root/"不得输出.obj"
        self.run_tool("jce_bin2obj", "--input", missing, "--output", output,
            "--symbol", "assets_pak_data", "--format", "coff", success=False)
        self.assertFalse(output.exists())
        self.run_tool("jce_cook", missing, output, success=False)
        self.assertFalse(output.exists())
        broken = self.root/"坏归档.pak"; broken.write_bytes(b"short")
        self.run_tool("jce_pak", "--inspect", broken, "--verify", success=False)


if __name__ == "__main__":
    unittest.main()
