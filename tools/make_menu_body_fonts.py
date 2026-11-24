#!/usr/bin/env python3
"""The in-game menu's text fonts (the menu's Text font, bbport.ini body_font): the regular weight of four fonts under
the SIL Open Font License 1.1, each cut down to the menu's Latin and Cyrillic text with TrueType outlines
(stb_truetype, which ImGui uses, reads them best) and without hinting and layout tables (ImGui does no shaping).

    python tools/make_menu_body_fonts.py <folder with the downloaded originals>

The originals (found by file name anywhere under the folder), from the fonts' own repositories:
    SourceSans3-Regular.ttf   https://github.com/adobe-fonts/source-sans  release 3.052R, TTF-source-sans-3.052R.zip
    FiraSans-Regular.ttf      https://github.com/mozilla/Fira             tag 4.202, ttf/
    EBGaramond-Regular.ttf    https://github.com/octaviopardo/EBGaramond12  fonts/ttf/ (commit 106a4a6d, 1.002)
    CrimsonPro-Regular.ttf    https://github.com/Fonthausen/CrimsonPro    fonts/ttf/ (commit 475ca6a0, 1.004)

Writes gpu/third_party/fonts/MenuBody-*.ttf and prints, per font, the sizes for BodyFonts in
gpu/shim/bbport_overlay.cpp (measured against the bundled DejaVu Sans). Needs fontTools.

A subset is a Modified Version under the licence: where the font declares a Reserved Font Name (Source Sans:
'Source'; Fira Sans: 'Fira') the subset's own names (family, full, PostScript and unique name) are the neutral
RENAMED ones, and its trademark note goes. The copyright and licence notices stay in every subset.
"""
import importlib.util
import math
import sys
from pathlib import Path

from fontTools import subset
from fontTools.pens.boundsPen import BoundsPen
from fontTools.ttLib import TTFont

ROOT = Path(__file__).resolve().parent.parent
FONTS = ROOT / 'gpu' / 'third_party' / 'fonts'
REFERENCE = FONTS / 'DejaVuSans.ttf'

# (original, subset, the name it carries instead of one with a Reserved Font Name or None, the C++ row's name)
BODY_FONTS = [
    ('SourceSans3-Regular.ttf', 'MenuBody-SourceSans3.ttf', 'BB Menu Sans A', 'source_sans'),
    ('FiraSans-Regular.ttf', 'MenuBody-FiraSans.ttf', 'BB Menu Sans B', 'fira_sans'),
    ('EBGaramond-Regular.ttf', 'MenuBody-EBGaramond.ttf', None, 'eb_garamond'),
    ('CrimsonPro-Regular.ttf', 'MenuBody-CrimsonPro.ttf', None, 'crimson_pro'),
]

# Basic Latin, Latin-1, Latin Extended-A, Cyrillic, and the punctuation and symbols of the menu's texts; what a font
# lacks comes from the fonts merged behind it (DejaVu Sans).
RANGES = [(0x20, 0x7E), (0xA0, 0xFF), (0x100, 0x17F), (0x400, 0x4FF)]
SYMBOLS = '×·≥≤≈≠−→←↑↓…–—‘’‚“”„‹›•′″™°€№✕○□△'

# the name records every subset keeps: copyright, family, style, unique name, full name, version, PostScript name,
# licence and its address
KEPT_NAMES = (0, 1, 2, 3, 4, 5, 6, 13, 14)


def unicodes():
    return sorted({c for first, last in RANGES for c in range(first, last + 1)} | {ord(ch) for ch in SYMBOLS})


def to_truetype(font):
    """CFF outlines to TrueType ones, as the Japanese font's tool does it."""
    spec = importlib.util.spec_from_file_location('make_overlay_font_ja', ROOT / 'tools' / 'make_overlay_font_ja.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.to_truetype(font)


def set_names(font, renamed):
    name = font['name']
    name.names = [record for record in name.names if record.nameID in KEPT_NAMES]
    if not renamed:
        return
    postscript = renamed.replace(' ', '') + '-Regular'
    for record in name.names:
        text = {1: renamed, 3: postscript, 4: renamed, 6: postscript}.get(record.nameID)
        if text is not None:
            record.string = text


def make_subset(source, target, renamed):
    options = subset.Options()
    options.layout_features = []  # ImGui does no shaping
    options.name_IDs = ['*']
    options.name_languages = ['*']
    options.notdef_outline = True
    options.hinting = False
    options.desubroutinize = True
    options.glyph_names = False
    font = TTFont(source, recalcTimestamp=False)  # (the same bytes on every run)
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=unicodes())
    subsetter.subset(font)
    if 'CFF ' in font:
        to_truetype(font)
    for table in ('GSUB', 'GPOS', 'GDEF', 'BASE', 'DSIG', 'kern', 'gasp'):
        if table in font:
            del font[table]
    font['post'].formatType = 3.0  # no glyph names
    set_names(font, renamed)
    font.save(target)
    return len(font.getBestCmap()), len(font.getGlyphOrder())


def metrics(path):
    """What sets a font's size on the screen, as shares of its line height (hhea ascent - descent: the height ImGui
    gives the font's nominal size): the x-height, the capital height, and the reach of a line of lower case letters
    (the top of 'd' to the bottom of 'p')."""
    font = TTFont(path)
    cmap, glyphs = font.getBestCmap(), font.getGlyphSet()

    def bounds(ch):
        pen = BoundsPen(glyphs)
        glyphs[cmap[ord(ch)]].draw(pen)
        return pen.bounds

    line = font['hhea'].ascent - font['hhea'].descent
    return {'x': bounds('x')[3] / line, 'cap': bounds('H')[3] / line,
            'reach': (bounds('d')[3] - bounds('p')[1]) / line, 'units': font['head'].unitsPerEm, 'line': line,
            'x_units': bounds('x')[3], 'cap_units': bounds('H')[3]}


def sizes(font, reference):
    """(glyph, line): how much larger than the reference the font's letters are drawn at the same nominal size, so
    that its x-height and capital height match the reference's (the mean of the two ratios: an old-style face with
    its small x-height does not get oversized capitals), and how much further apart its lines are, so that the lower
    case letters fill the same share of the line as the reference's."""
    glyph = math.sqrt((reference['x'] / font['x']) * (reference['cap'] / font['cap']))
    line = font['reach'] * glyph / reference['reach']
    return glyph, line


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    folder = Path(sys.argv[1])
    reference = metrics(REFERENCE)
    print(f"{REFERENCE.name}: x-height {reference['x_units']}/{reference['line']} = {reference['x']:.4f} of the line, "
          f"capitals {reference['cap']:.4f}, lower case reach {reference['reach']:.4f}")
    FONTS.mkdir(parents=True, exist_ok=True)
    for original, output, renamed, row in BODY_FONTS:
        found = sorted(folder.rglob(original))
        if not found:
            print(f'{original}: not found under {folder}')
            return 1
        target = FONTS / output
        characters, glyphs = make_subset(found[0], target, renamed)
        m = metrics(found[0])
        glyph, line = sizes(m, reference)
        print(f"{output}: {characters} characters, {glyphs} glyphs, {target.stat().st_size} bytes"
              f"{', named ' + repr(renamed) if renamed else ''}; {m['units']} units per em, x-height "
              f"{m['x_units']}/{m['line']} = {m['x']:.4f} (ratio {reference['x'] / m['x']:.3f}), capitals "
              f"{m['cap_units']}/{m['line']} = {m['cap']:.4f} (ratio {reference['cap'] / m['cap']:.3f}), reach "
              f"{m['reach']:.4f}  ->  {row}: glyph {glyph:.3f}, line {line:.3f}")
    return 0


if __name__ == '__main__':
    sys.exit(main())
