# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Build a separate OFL 1.1 UI font from the pinned Bravura OTF, without network access."""
import hashlib
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "downloads/python"))
import fontTools
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

if fontTools.__version__ != "4.53.1":
    raise RuntimeError("Use fontTools==4.53.1 for reproducible output")
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "downloads/fonts/Bravura.otf"
if hashlib.sha256(source.read_bytes()).hexdigest() != "cdf0f893ee1fdb64b7f6713d71ee0dcfc349c0ac01429a8e451b01a9e79f5f3b":
    raise ValueError("Use the original Bravura.otf pinned in resources/resource_manifest.json")

# SMuFL code point, ink width, bottom and top in thousandths of the UI em.
# Music fonts use the staff line as origin. Centre the symbols on the Latin capitals instead.
boxes = {
    0xE260: (358, -80, 860),  # flat
    0xE261: (292, -112, 832),
    0xE262: (414, -112, 832),
    0xE263: (485, 120, 600),  # double sharp
    0xE264: (624, -80, 860),
    0xE265: (851, -112, 832),
    0xE266: (911, -80, 860),
    0xEE60: (378, 145, 575),  # Kite up and down
    0xEE61: (378, 145, 575),
}
original = TTFont(source, recalcTimestamp=False)
glyphs = original.getGlyphSet()
cmap = original.getBestCmap()
names = {cp: cmap[cp] for cp in boxes}
outlines = {".notdef": TTGlyphPen(None).glyph()}
metrics = {".notdef": (500, 0)}
for cp, (width, bottom, top) in boxes.items():
    name = names[cp]
    bounds = BoundsPen(glyphs)
    glyphs[name].draw(bounds)
    x0, y0, x1, y1 = bounds.bounds
    sx, sy = width / (x1 - x0), (top - bottom) / (y1 - y0)
    pad = 40 if cp >= 0xEE60 else 50
    pen = TTGlyphPen(None)
    quadratic = Cu2QuPen(pen, max_err=0.75, reverse_direction=True)
    glyphs[name].draw(TransformPen(quadratic, (sx, 0, 0, sy, pad - x0*sx, bottom - y0*sy)))
    outlines[name] = pen.glyph()
    metrics[name] = (width + 2*pad, pad)

font = FontBuilder(1000, isTTF=True)
font.setupGlyphOrder(list(outlines))
font.setupCharacterMap(names)
font.setupGlyf(outlines)
font.setupHorizontalMetrics(metrics)
font.setupHorizontalHeader(ascent=900, descent=-150)
family = "Centweave Accidentals"
font.setupNameTable({
    "copyright": original["name"].getDebugName(0),
    "familyName": family, "styleName": "Regular", "fullName": family + " Regular",
    "uniqueFontIdentifier": "CentweaveAccidentals-Regular 1.000",
    "psName": "CentweaveAccidentals-Regular", "version": "Version 1.000",
    "description": "Nine SMuFL glyphs derived from Bravura 1.482, rescaled for inline notation.",
    "licenseDescription": "SIL Open Font License, Version 1.1. See the copyright field for the full text.",
    "licenseInfoURL": "https://openfontlicense.org/",
})
font.setupOS2(sTypoAscender=900, sTypoDescender=-150, usWinAscent=900, usWinDescent=150, fsType=0)
font.setupPost()
font.font["head"].created = font.font["head"].modified = original["head"].created
font.font.recalcTimestamp = False
font.save(root / "resources/fonts/CentweaveAccidentals-Regular.ttf")
