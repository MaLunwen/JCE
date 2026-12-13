"""Reproduce the stock fallback extension from its previous release and Noto Sans CJK.

Requires fontTools 4.61.1 for a byte-identical build. Both input fonts are pinned.
The base directory contains JCE-CJK-Fallback.ttf, its provenance and OFL notice.
The donor is the unmodified NotoSansCJK-Regular.ttc collection, version 2.004.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path

import fontTools
from fontTools.misc.roundTools import otRound
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

NAME = "JCE-CJK-Fallback"
BASE_HASH = "72ec3c0f59ff4ace2daaf9a8aa091094ed10029932fbf82be7f3a37316af5fc7"
DONOR_HASH = "b76b0433203017ca80401b2ee0dd69350349871c4b19d504c34dbdd80541690a"
# Face index, the font's PostScript name, and the missing characters in that locale.
FACES = (
    (0, "NotoSansCJKjp-Regular", "講"),
    (1, "NotoSansCJKkr-Regular", "민퀄욕숲"),
    (3, "NotoSansCJKtc-Regular", "鑲擱禮館"),
)
DONOR_NOTICE = (
    "Copyright 2014-2021 Adobe (http://www.adobe.com/), Noto Sans CJK.\n"
    "Copyright 2010-2012 Google Corporation, as credited in the Debian noto-cjk copyright file."
)
BUDGET = 3 * 1024 * 1024


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def add_glyph(base, donor, cp):
    target_name = f"uni{cp:04X}"
    if cp in base.getBestCmap() or target_name in base["glyf"]:
        raise ValueError(f"glyph U+{cp:04X} is already present")
    source_name = donor.getBestCmap()[cp]
    scale = base["head"].unitsPerEm / donor["head"].unitsPerEm
    # CFF contours run in the opposite direction from TrueType contours.
    # Work in target units so the cubic-to-quadratic tolerance stays at one unit.
    draw_pen = TTGlyphPen(None)
    quadratic = Cu2QuPen(draw_pen, max_err=1.0, reverse_direction=True)
    transform = TransformPen(quadratic, (scale, 0, 0, scale, 0, 0))
    donor.getGlyphSet()[source_name].draw(transform)
    outline = draw_pen.glyph()
    base["glyf"][target_name] = outline
    outline.recalcBounds(base["glyf"])
    for name in ("hmtx", "vmtx"):
        advance, bearing = donor[name][source_name]
        base[name][target_name] = (otRound(advance * scale), otRound(bearing * scale))
    for table in base["cmap"].tables:
        if table.isUnicode() and table.format in (4, 12):
            table.cmap[cp] = target_name
    return target_name


def extend(base_dir, donor_path, output):
    face = NAME + ".ttf"
    if sha256((base_dir / face).read_bytes()) != BASE_HASH:
        raise ValueError("the base font differs from the previous stock fallback")
    if sha256(donor_path.read_bytes()) != DONOR_HASH:
        raise ValueError("the donor differs from the pinned Noto Sans CJK collection")
    # Read metadata before writing so the output directory may coincide with base_dir.
    manifest_name = NAME + "-provenance.json"
    manifest = json.loads((base_dir / manifest_name).read_bytes())
    notice_name = NAME + "-OFL.txt"
    original_notice = (base_dir / notice_name).read_text(encoding="utf-8")
    output.mkdir(parents=True, exist_ok=True)
    with TTFont(base_dir / face, recalcBBoxes=False, recalcTimestamp=False) as base:
        order = list(base.getGlyphOrder())
        sources = {}
        for index, expected_name, chars in FACES:
            with TTFont(donor_path, fontNumber=index) as donor:
                if donor["name"].getDebugName(6) != expected_name:
                    raise ValueError(f"unexpected face {index}")
                sources[expected_name] = [f"U+{ord(char):04X}" for char in chars]
                for char in chars:
                    order.append(add_glyph(base, donor, ord(char)))
        base.setGlyphOrder(order)
        base["head"].fontRevision = 1.523
        for record in base["name"].names:
            if record.nameID == 0:
                record.string = (record.toUnicode() + "\n" + DONOR_NOTICE).encode(record.getEncoding())
            elif record.nameID == 3:
                record.string = "JCE CJK Fallback:1.1".encode(record.getEncoding())
            elif record.nameID == 5:
                record.string = "Version 1.523; JCE CJK Fallback (LXGW WenKai 1.522; Noto Sans CJK 2.004)".encode(record.getEncoding())
        buffer = io.BytesIO()
        base.save(buffer)
        result = buffer.getvalue()
        if len(result) > BUDGET:
            raise ValueError("the result exceeds the 3 MiB stock font budget")
        manifest.update(bytes=len(result), sha256=sha256(result), codepoints=len(base.getBestCmap()),
                        glyphs=len(order), coverage="Editor translations, GB2312 level one and selected UI symbols")
        manifest["extension"] = {
            "base_sha256": BASE_HASH,
            "source": "https://github.com/notofonts/noto-cjk",
            "source_file": "NotoSansCJK-Regular.ttc",
            "source_version": "2.004",
            "source_sha256": DONOR_HASH,
            "source_faces": sources,
            "license": "OFL-1.1",
            "tool": "tools/assets/extend_stock_cjk.py",
            "fonttools_version": fontTools.__version__,
            "conversion": "CFF to unhinted quadratic TrueType; maximum approximation error 1 design unit before integer rounding",
        }
    (output / face).write_bytes(result)
    (output / manifest_name).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    # The base and donor share SIL OFL 1.1. Keep the original notice and complete license.
    before, after = original_notice.split("\n\n", 1)
    (output / notice_name).write_text(before + "\n" + DONOR_NOTICE + "\n\n" + after,
                                     encoding="utf-8", newline="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_dir", type=Path)
    parser.add_argument("donor_ttc", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    extend(args.base_dir, args.donor_ttc, args.output)
