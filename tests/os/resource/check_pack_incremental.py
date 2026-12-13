"""Exercise the actual host packer and compare delivered outputs to a full cook."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile


def pack(tool, assets, output, enabled, level):
    command = [str(tool), "--resource-dir", str(assets), "--level", str(level),
               "--pak-file", "out.pak", "--obj-file", "out.obj", "--obj-format", "coff",
               "--obj-arch", "x64", "--header-file", "out.h", "--manifest-file", "out.cmake",
               "--json", "bom.json"]
    run = subprocess.run(command, cwd=output, env={**os.environ, "JCE_PAK_INCREMENTAL": str(int(enabled))},
                         capture_output=True, check=True)
    return re.search(rb"reused (\d+) of (\d+) entry payloads", run.stdout)


def check(tool, root):
    assets, warm, full = (root / name for name in ("inputs", "incremental", "clean"))
    for path in (assets, warm, full):
        path.mkdir()
    (assets / "shared.bin").write_bytes(bytes(range(73)) * 1024)
    edit = assets / "edit.bin"
    edit.write_bytes(b"original" * 8192)

    def compare(hits, total, level=19):
        result = pack(tool, assets, warm, True, level)
        pack(tool, assets, full, False, level)
        if not result or tuple(map(int, result.groups())) != (hits, total):
            raise ValueError(f"Expected {hits} of {total} reusable entries, got {result}")
        for name in ("out.pak", "out.obj", "out.h", "out.cmake", "bom.json"):
            if (warm / name).read_bytes() != (full / name).read_bytes():
                raise ValueError(f"Incremental {name} differs from full cook")

    compare(0, 2)
    compare(2, 2)
    edit.write_bytes(b"modified" * 8192)
    os.utime(edit, (946684800, 946684800))
    compare(1, 2)
    edit = edit.rename(assets / "renamed.bin")
    compare(1, 2)
    edit.unlink()
    compare(1, 1)
    compare(0, 1, 20)
    (warm / "out.pak.jce-reuse").write_bytes(b"truncated")
    compare(0, 1, 20)
    (warm / "out.pak").write_bytes(b"truncated")
    compare(0, 1, 20)

    if pack(tool, assets, warm, True, 3):
        raise ValueError("Unexpected reuse during low-level packing")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as scratch:
        check(Path(sys.argv[1]).resolve(), Path(scratch))
