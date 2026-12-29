"""Draw the title logo (slanted block letters with a deep edge, as on the comics of the time) as Genesis tiles."""
import struct
import sys
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import rgb888_to_md, md_to_rgb888, pack_tile_4bpp

BUILD = Path(__file__).resolve().parent.parent / "build"
WORD = "MUTANTS"
W, H, S = 288, 88, 4  # pixels on the Genesis; drawn S times larger

# Letters on a 10-high grid; every polygon is (x, y) with y down
LETTERS = {
    "M": (9.4, [[(0, 0), (3, 0), (4.7, 4.2), (6.4, 0), (9.4, 0), (9.4, 10), (6.7, 10), (6.7, 5), (5.4, 8.2), (4, 8.2), (2.7, 5), (2.7, 10), (0, 10)]]),
    "U": (8.0, [[(0, 0), (2.8, 0), (2.8, 7.4), (5.2, 7.4), (5.2, 0), (8, 0), (8, 8.6), (6.6, 10), (1.4, 10), (0, 8.6)]]),
    "T": (7.4, [[(0, 0), (7.4, 0), (7.4, 2.6), (5.1, 2.6), (5.1, 10), (2.3, 10), (2.3, 2.6), (0, 2.6)]]),
    "A": (8.8, [[(2.9, 0), (4.4, 0), (4.4, 3.2), (2.8, 10), (0, 10)], [(4.4, 0), (5.9, 0), (8.8, 10), (6, 10), (4.4, 3.2)], [(2.2, 6), (6.6, 6), (7, 8), (1.8, 8)]]),
    "N": (8.2, [[(0, 0), (2.8, 0), (5.5, 5.2), (5.5, 0), (8.2, 0), (8.2, 10), (5.4, 10), (2.7, 4.8), (2.7, 10), (0, 10)]]),
    "S": (7.4, [[(1.2, 0), (7.4, 0), (7.4, 2.4), (2.8, 2.4), (2.8, 3.8), (6.2, 3.8), (7.4, 5), (7.4, 8.8), (6.2, 10), (0, 10), (0, 7.6), (4.6, 7.6), (4.6, 6.2),
                 (1.2, 6.2), (0, 5), (0, 1.2)]]),
}

# 0 clear; 1-3 belong to the font (black, orange, white)
PAL = np.array([(0, 0, 0), (0, 0, 0), (255, 145, 0), (255, 255, 255),
                (255, 255, 145), (255, 255, 0), (255, 218, 0), (255, 182, 0), (255, 109, 0), (255, 72, 0), (218, 0, 0),
                (0, 0, 109), (0, 36, 182), (0, 109, 255), (109, 182, 255), (72, 0, 0)], np.uint8)


def mask(shift):
    """The word as a large mask; letters shrink towards the middle, like a banner bent backwards."""
    im = Image.new("L", (W * S, H * S), 0)
    d = ImageDraw.Draw(im)
    total = sum(LETTERS[c][0] for c in WORD) + (len(WORD) - 1) * 0.7
    x, unit = 0.0, (W - 34) / total
    for c in WORD:
        for poly in LETTERS[c][1]:
            pts = []
            for px, py in poly:
                u = (x + px) / total                      # 0..1 along the word
                bend = 4 * (u - 0.5) ** 2                 # 1 at the ends, 0 in the middle
                top, bot = 16 - 10 * bend, 66 + 4 * bend
                yy = top + (bot - top) * py / 10
                pts.append(((8 + (x + px) * unit + shift[0] + (5 - py) * 0.6) * S, (yy + shift[1]) * S))
            d.polygon(pts, fill=255)
        x += LETTERS[c][0] + 0.7
    return im


def small(im):
    return np.asarray(im.resize((W, H), Image.BOX)) >= 128


def main():
    out = np.zeros((H, W), np.uint8)
    face = mask((0, 0))
    deep = np.zeros((H, W), bool)
    n = 14
    for i in range(n, 0, -1):       # the sides, darkest at the back
        m = small(mask((i * 0.75, i)))
        out[m] = 11 if i > n * 2 // 3 else (12 if i > n // 3 else 13)
        deep |= m
    m = small(face)
    rim = small(face.filter(ImageFilter.MaxFilter(2 * S + 1)))
    out[rim] = 1
    ys = np.arange(H)[:, None].repeat(W, 1).astype(float)
    # yellow above, a hot band, red below, with ordered dither between the steps
    pos = np.clip((ys - 8) / 58, 0, 0.999) * 6
    bayer = np.tile(np.array([[0, 2], [3, 1]]) / 4 + 0.125, (H // 2, W // 2))
    step = np.clip(np.floor(pos + bayer - 0.5), 0, 6).astype(int)
    out[m] = (4 + step)[m]
    inner = small(face.filter(ImageFilter.MinFilter(2 * S + 1)))
    up = np.zeros_like(m)
    up[1:] = m[:-1]
    out[m & ~up] = 3                # a light upper edge
    left = np.zeros_like(m)
    left[:, 1:] = m[:, :-1]
    out[m & ~left & ~inner] = 4
    # black line around everything
    solid = (out != 0).astype(np.uint8) * 255
    line = np.asarray(Image.fromarray(solid).filter(ImageFilter.MaxFilter(3))) > 0
    out[line & (out == 0)] = 1

    tiles, seen, mp = [], {}, []
    for ty in range(H // 8):
        for tx in range(W // 8):
            t = out[ty * 8:ty * 8 + 8, tx * 8:tx * 8 + 8]
            if not t.any():
                mp.append(0)
                continue
            if t.tobytes() not in seen:
                for f, v in ((3, t[::-1, ::-1]), (2, t[::-1]), (1, t[:, ::-1]), (0, t)):
                    seen[v.tobytes()] = (len(tiles) + 1, f)
                tiles.append(t.copy())
            i, f = seen[t.tobytes()]
            mp.append(f << 11 | i)
    assert len(tiles) <= 540, len(tiles)
    head = 8 + 32 + len(mp) * 2
    pad = -head % 32
    (BUILD / "title.bin").write_bytes(
        struct.pack(">4H", W // 8, H // 8, len(tiles), head + pad) + rgb888_to_md(PAL).astype(">u2").tobytes()
        + struct.pack(f">{len(mp)}H", *mp) + bytes(pad) + b"".join(pack_tile_4bpp(t) for t in tiles))
    (BUILD / "previews").mkdir(exist_ok=True)
    Image.fromarray(md_to_rgb888(rgb888_to_md(PAL))[out]).resize((W * 3, H * 3), 0).save(BUILD / "previews/title_logo.png")
    print(f"Title logo: {len(tiles)} tiles")


if __name__ == "__main__":
    main()
