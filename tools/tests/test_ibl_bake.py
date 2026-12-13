"""Offline IBL payload validation negatives, without a graphics device."""
import importlib.util
from pathlib import Path
import struct
import unittest
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("bake_ibl", ROOT / "tools/assets/bake_ibl.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
from tools.assets.pack_ibl_stock import pack

class IblPayloadTests(unittest.TestCase):
    def test_embedded_channels_preserve_every_bit_of_the_stock_bake(self):
        reference = (ROOT / "engine/src/renderer/data/brdf_256.f16").read_bytes()
        packed = pack(reference)
        self.assertEqual(len(packed), 4 + 256 * 256 * 4)
        self.assertEqual(packed[:4], b"JRG1")
        reconstructed = b"".join(pair + b"\0\0\0\x3c"
            for pair, in struct.iter_unpack("<4s", packed[4:]))
        self.assertEqual(reconstructed, reference)
        for corrupted in (reference[:-1],
                          reference[:-4] + b"\0\x80" + reference[-2:],
                          reference[:-2] + b"\0\0"):
            with self.assertRaises(ValueError):
                pack(corrupted)

    def test_canonical_payload_and_bad_channels(self):
        data = struct.pack("<4e", .5, .1, 0, 1) * (256 * 256)
        module.validate(data)
        for changed in (data[:-1], struct.pack("<4e", float("nan"), .1, 0, 1) + data[8:],
                        struct.pack("<4e", .5, .1, 1, 1) + data[8:],
                        struct.pack("<4e", .5, .1, 0, 0) + data[8:]):
            with self.assertRaises(ValueError):
                module.validate(changed)
if __name__ == "__main__":
    unittest.main()
