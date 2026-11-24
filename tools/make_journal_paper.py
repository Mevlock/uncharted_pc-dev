#!/usr/bin/env python3
"""The paper of the in-game menu's "Drake's journal" style: gpu/shim/assets/journal_paper.png (checked in), made
from the photo "Empty Brown Canvas" (https://www.pexels.com/photo/empty-brown-canvas-235985/, by Pixabay on
Pexels, Pexels licence: packaging/windows/licenses/journal-paper-LICENSE.txt).

    python tools/make_journal_paper.py <the photo, 3000 x 2005 JPEG>

The photo is scaled to 1024 pixels wide (a paper has no fine detail to lose; the menu draws its own fine grain on
top) and its middle, where the menu's text stands, is evened out and lightened a little so dark ink reads well
everywhere: there the picture is drawn towards its own blurred self (the folds and specks fade) and towards a
lighter tone; the aged edges and corners stay as they are. Last, the round stain a cup left at the lower right is
taken out (retouch): its place gets the paper's fine texture from just above it over the colours of its own
surroundings, blended in softly. 8-bit RGB PNG without interlacing, which is what the overlay's own PNG reader
takes (bbport_overlay.cpp DecodePng). Needs Pillow and NumPy.
"""
import sys
from pathlib import Path

import numpy as np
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


# The round stain, in the 1024 x 684 picture: its box, where the texture for it is taken from (so many rows above),
# the blur that parts fine texture from colour, the width of the box's edges its colours are filled in from, and
# the width of the soft blend at the box's border.
STAIN = (815, 970, 495, 620)   # x0, x1, y0, y1
STAIN_TEXTURE_ROWS_ABOVE = 125
STAIN_BLUR = 18
STAIN_EDGE = 6
STAIN_FEATHER = 20.0


def retouch(paper):
    """The picture without the round stain."""
    def blurred(array):
        image = Image.fromarray(np.clip(array, 0, 255).astype(np.uint8))
        return np.asarray(image.filter(ImageFilter.GaussianBlur(STAIN_BLUR))).astype(np.float32)

    x0, x1, y0, y1 = STAIN
    a = np.asarray(paper).astype(np.float32)
    # the fine texture (the picture less its blur) of the same box further up
    texture = (a - blurred(a))[y0 - STAIN_TEXTURE_ROWS_ABOVE:y1 - STAIN_TEXTURE_ROWS_ABOVE, x0:x1]
    # the colours: the box filled row by row from its left edge to its right edge, then blurred
    filled = a.copy()
    across = np.linspace(0, 1, x1 - x0)[:, None]
    for y in range(y0, y1):
        left = a[y, x0 - STAIN_EDGE:x0].mean(0)
        right = a[y, x1:x1 + STAIN_EDGE].mean(0)
        filled[y, x0:x1] = left * (1 - across) + right * across
    new = blurred(filled)[y0:y1, x0:x1] + texture
    # blended in over a soft border
    yy, xx = np.mgrid[y0:y1, x0:x1]
    weight = np.minimum.reduce([(xx - x0) / STAIN_FEATHER, (x1 - 1 - xx) / STAIN_FEATHER,
                                (yy - y0) / STAIN_FEATHER, (y1 - 1 - yy) / STAIN_FEATHER]).clip(0, 1)[..., None]
    a[y0:y1, x0:x1] = a[y0:y1, x0:x1] * (1 - weight) + new * weight
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))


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
    paper = retouch(paper)
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    paper.save(OUTPUT, 'PNG', optimize=True)
    centre = paper.resize((1, 1), Image.BOX, box=(WIDTH * 0.3, height * 0.3, WIDTH * 0.7, height * 0.7)).getpixel((0, 0))
    print(f'{OUTPUT.name}: {paper.width} x {paper.height}, {OUTPUT.stat().st_size} bytes, middle {centre}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
