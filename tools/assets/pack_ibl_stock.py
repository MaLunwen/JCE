"""Encode the fixed BRDF stock as little-endian RG pairs with constant B/A."""
import argparse
from pathlib import Path
import struct
import tempfile


def pack(source):
    if len(source) != 256 * 256 * 8:
        raise ValueError("expected a 256 x 256 RGBA16F reference")
    payload = bytearray(b"JRG1")
    for rg, blue, alpha in struct.iter_unpack("<4sHH", source):
        if blue != 0 or alpha != 0x3C00:
            raise ValueError("the BRDF reference contains nonconstant blue or alpha")
        payload.extend(rg)
    return payload


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    payload = pack(args.input.read_bytes())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as folder:
        pending = Path(folder) / "brdf.jrg"
        pending.write_bytes(payload)
        pending.replace(args.output)


if __name__ == "__main__":
    main()
