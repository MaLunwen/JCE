"""Round-trip material alpha semantics through the actual indexed GLB cooker."""
import base64
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

def triangle_scene():
    positions = struct.pack("<9f", 0,0,0, 1,0,0, 0,1,0)
    materials = []
    for i, mode in enumerate(("OPAQUE", "BLEND", "MASK", "MASK")):
        material = {"pbrMetallicRoughness": {"baseColorFactor": [(i+1)/4, 0, 0, .5]}}
        if mode != "OPAQUE":
            material["alphaMode"] = mode
        if mode == "MASK":
            material["alphaCutoff"] = .65 if i == 2 else .35
        materials.append(material)
    data_uri = "data:application/octet-stream;base64," + base64.b64encode(positions).decode("ascii")
    return {"asset":{"version":"2.0"}, "scene":0, "scenes":[{"nodes":[0]}], "nodes":[{"mesh":0}],
            "buffers":[{"byteLength":len(positions),"uri":data_uri}],
            "bufferViews":[{"buffer":0,"byteLength":len(positions),"target":34962}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",
                          "min":[0,0,0],"max":[1,1,0]}],
            "materials":materials, "meshes":[{"primitives":[
                {"attributes":{"POSITION":0},"material":i} for i in range(len(materials))]}]}

class CookedGlbAlpha(unittest.TestCase):
    def test_referenced_materials_keep_their_modes_and_cutoffs(self):
        exe = "jce_cook.exe" if os.name == "nt" else "jce_cook"
        override = os.environ.get("JCE_TEST_COOK_EXE")
        cook = Path(override) if override else ROOT / "build/host/tools" / exe
        if not override and not cook.is_file():
            self.skipTest("Build host tools or set JCE_TEST_COOK_EXE")
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder)/"input.gltf"
            target = Path(folder)/"cooked.glb"
            source.write_text(json.dumps(triangle_scene()),encoding="utf8")
            result = subprocess.run([str(cook),"--convert-model",str(source),"--out",str(target)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            data = target.read_bytes()
        magic, version, total, size, tag = struct.unpack_from("<4sIII4s",data)
        self.assertEqual((magic,version,total,tag), (b"glTF",2,len(data),b"JSON"))
        doc = json.loads(data[20:20+size])
        self.assertEqual(doc["asset"]["generator"],"jce-indexed-glb")
        used = {p["material"] for mesh in doc["meshes"] for p in mesh["primitives"]}
        rows = []
        for index in used:
            material = doc["materials"][index]
            rgba = material["pbrMetallicRoughness"]["baseColorFactor"]
            self.assertAlmostEqual(rgba[3], .5)
            rows.append((round(rgba[0],2),material.get("alphaMode","OPAQUE"),
                         round(material.get("alphaCutoff",.5),5)))
        self.assertEqual(sorted(rows),[(.25,"OPAQUE",.5),(.5,"BLEND",.5),
                                       (.75,"MASK",.65),(1,"MASK",.35)])

if __name__ == "__main__":
    unittest.main()
