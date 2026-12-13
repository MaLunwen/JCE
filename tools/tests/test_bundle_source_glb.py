"""Check the opted-in GLB bytes using the shipping bundle cook and archive reader."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


def triangle_glb():
    binary = struct.pack("<9f", 0, 0, 0, 1, 0, 0, 0, 1, 0)
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
           "nodes": [{"mesh": 0}], "meshes": [{"primitives": [{"attributes": {"POSITION": 0}}]}],
           "buffers": [{"byteLength": len(binary)}],
           "bufferViews": [{"buffer": 0, "byteLength": len(binary)}],
           "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3,
                          "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]}]}
    header = json.dumps(doc).encode("ascii")
    header += b" " * (-len(header) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, 28 + len(header) + len(binary), len(header), b"JSON")
            + header + struct.pack("<I4s", len(binary), b"BIN\0") + binary)


class SourceGlbTest(unittest.TestCase):
    def test_preservation_requires_explicit_boolean_true(self):
        tools = Path(os.environ.get("JCE_TEST_HOST_TOOLS", Path(__file__).resolve().parents[2] / "dist/sdk/windows-x64-dist/bin"))
        suffix = ".exe" if os.name == "nt" else ""
        packer, reader = (tools / (tool + suffix) for tool in ("jce_bundle_pack", "jce_pak"))
        if not (packer.is_file() and reader.is_file()):
            self.skipTest("Set JCE_TEST_HOST_TOOLS to the SDK host-tool directory")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            resources = root / "resources"
            resources.mkdir()
            original = triangle_glb()
            entities = []
            options = {"authored": True, "default": None, "disabled": False, "string": "true"}
            for index, (name, value) in enumerate(options.items(), 1):
                mesh = name + ".glb"
                (resources / mesh).write_bytes(original)
                if value is not None:
                    (resources / (mesh + ".import.json")).write_text(json.dumps({"preserveSourceGlb": value}))
                entities.append({"id": index, "name": name, "parentId": 0, "components": [
                    {"type": "Transform"}, {"type": "MeshRenderer", "meshPath": mesh}]})
            scene = resources / "test.scene.json"
            scene.write_text(json.dumps({"contract": {"name": "jce.scene", "major": 1, "minor": 0},
                                         "scene": {"version": 1, "entities": entities}}))
            out = root / "out"
            subprocess.run([packer, "--resource-root", resources, "--scene", scene, "--out", out,
                            "--single-file", "--id", "models", "--cook-assets"], check=True)
            for name, value in options.items():
                with self.subTest(asset=name):
                    entry = name + ".glb"
                    target = root / entry
                    subprocess.run([reader, "--inspect", out / "models.jbundle", "--read-entry", entry,
                                    "--out", target, "--quiet"], check=True)
                    self.assertEqual(value is True, target.read_bytes() == original)


if __name__ == "__main__":
    unittest.main()
