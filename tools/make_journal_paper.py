#!/usr/bin/env python3
"""The paper of the in-game menu's "Drake's journal" style: gpu/shim/assets/journal_paper.png (checked in), made
from the photo "Empty Brown Canvas" (https://www.pexels.com/photo/empty-brown-canvas-235985/, by Pixabay on
Pexels, Pexels licence: packaging/windows/licenses/journal-paper-LICENSE.txt).

    python tools/make_journal_paper.py <the photo, 3000 x 2005 JPEG>

The photo is scaled to 1024 pixels wide (a paper has no fine detail to lose; the menu draws its own fine grain on
top) and its middle, where the menu's text stands, is evened out and lightened a little so dark ink reads well
everywhere: there the picture is drawn towards its own blurred self (the folds and specks fade) and towards a
lighter tone; the aged edges and corners stay as they are. 8-bit RGB PNG without interlacing, which is what the
overlay's own PNG reader takes (bbport_overlay.cpp DecodePng). Needs Pillow.
"""
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
OUTPUT = ROOT / 'gpu' / 'shim' / 'assets' / 'journal_paper.png'
WIDTH = 1024
# The reading area: full effect inside INNER (of the half width / height), none beyond OUTER.
INNER, OUTER = 0.55, 0.92
FLATTEN = 0.55   # how far the middle goes towards its blurred self
LIGHTEN = 0.10   # ... and then towards LIGHT
LIGHT = (232, 212, 174)


def reading_mask(size):
    """White where the text stands, black at the edges, smooth in between (the sheet's own shape)."""
    width, height = size
    mask = Image.new('L', size)
    pixels = mask.load()
    for y in range(height):
        dy = abs((y + 0.5) / height - 0.5) * 2.0
        for x in range(width):
            dx = abs((x + 0.5) / width - 0.5) * 2.0
            d = max(dx, dy) * 0.5 + (dx ** 4 + dy ** 4) ** 0.25 * 0.5
            t = min(1.0, max(0.0, (OUTER - d) / (OUTER - INNER)))
            pixels[x, y] = int(255 * t * t * (3.0 - 2.0 * t) + 0.5)
    return mask


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    photo = Image.open(sys.argv[1]).convert('RGB')
    height = round(photo.height * WIDTH / photo.width)
    paper = photo.resize((WIDTH, height), Image.LANCZOS)
    mask = reading_mask(paper.size)
    even = paper.filter(ImageFilter.GaussianBlur(WIDTH / 16))
    middle = Image.blend(paper, even, FLATTEN)
    middle = Image.blend(middle, Image.new('RGB', paper.size, LIGHT), LIGHTEN)
    paper = Image.composite(middle, paper, mask)
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    paper.save(OUTPUT, 'PNG', optimize=True)
    centre = paper.resize((1, 1), Image.BOX, box=(WIDTH * 0.3, height * 0.3, WIDTH * 0.7, height * 0.7)).getpixel((0, 0))
    print(f'{OUTPUT.name}: {paper.width} x {paper.height}, {OUTPUT.stat().st_size} bytes, middle {centre}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
