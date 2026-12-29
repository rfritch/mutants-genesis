"""Convert the eight arcade stages at full length, plus the status bar font, to Genesis format.

The camera only moves right, so tiles stream: every tile owns a video memory cell only for the stretch of the stage
where it can be seen, and the cells are handed out here, offline. That gives each stage thousands of different
tiles although only 959 fit at a time. Both 15-colour palettes are shared by both planes; each tile uses the better.
"""
import json
import struct
import sys
from pathlib import Path
import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM, STAGE_INFO, rgb888_to_md, md_to_rgb888, pack_tile_4bpp
from convert_sprites import best_palette, dist

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
PREVIEW = BUILD / "previews"

VRAM_TILES = 960   # tiles 0..959 (0 stays blank)
VIEW = 42          # columns drawn ahead of the camera column
AHEAD = 6          # columns of camera travel between "may be loaded" and "must be there"

# Per stage: y of the visible 192 lines in the 256-line picture; sections of the front layer (first map row counted
# from the ground, x from, x to); the back layer: None, "join" = fixed to the front one, or sections scrolling at half
# speed; colour behind everything.
STAGES = [
    (32, [(0, 32, 2304)], "join", (24, 8, 8)),
    (32, [(0, 160, 3296)], "join", (0, 0, 0)),
    (24, [(0, 32, 3296)], [(0, 32, 1856)], (48, 96, 160)),
    (32, [(0, 32, 2592)], [(0, 32, 1504)], (0, 0, 0)),
    (32, [(16, 32, 1376), (4, 1376, 3072)], [(0, 0, 768), (0, 0, 768), (0, 0, 768)], (76, 50, 42)),
    (32, [(0, 32, 2656)], "join", (0, 0, 0)),
    (32, [(0, 32, 3872)], [(0, 32, 1248), (0, 2336, 2848), (0, 2336, 2848)], (0, 0, 24)),
    (32, [(0, 0, 544)], [(0, 0, 544)], (16, 8, 32)),
]


def layer(rom, stage, front, base, x0, x1, palram):
    """Picture (256 lines) and mask of one layer from map row `base` (0 = lowest) upwards."""
    d = rom.get_stage_desc(stage)
    mp, mt, stride = (d[4], d[5], d[8]) if front else (d[6], d[7], d[9])
    c0, c1 = x0 // 32, -(-x1 // 32)
    rgb, mask = np.zeros((256, (c1 - c0) * 32, 3), np.uint8), np.zeros((256, (c1 - c0) * 32), bool)
    for r in range(8):
        for c in range(c0, min(c1, stride // 2)):
            a = mt + rom.u16(mp + (base + 7 - r) * stride + c * 2)
            if a + 18 > len(rom.rom68k):
                continue
            at, hi = rom.rom68k[a], rom.rom68k[a + 1]
            p = palram[((at & 0x7C) >> 2) * 16:][:16]
            for k in range(16):
                px = rom.tiles_px[hi << 8 | rom.rom68k[a + 2 + k]]
                y, x = r * 32 + k // 4 * 8, (c - c0) * 32 + k % 4 * 8
                rgb[y:y + 8, x:x + 8] = p[px]
                mask[y:y + 8, x:x + 8] = px != 0
    o = x0 - c0 * 32
    return rgb[:, o:o + x1 - x0], mask[:, o:o + x1 - x0]


def cells(rgb, mask):
    """Cut into 8x8 cells, column by column: colours as numbers (-1 = clear), shape (columns, 24, 64)."""
    v = rgb[..., 0].astype(np.int32) << 16 | rgb[..., 1].astype(np.int32) << 8 | rgb[..., 2]
    v = np.where(mask, v, -1)
    h, w = v.shape
    return v.reshape(h // 8, 8, w // 8, 8).transpose(2, 0, 1, 3).reshape(w // 8, h // 8, 64)


def choose_palettes(tiles):
    """tiles: (n, 64) colour numbers. Returns two palettes, the better one per tile, and the pictures as 0..15."""
    cols, inv = np.unique(tiles, return_inverse=True)
    inv = inv.reshape(tiles.shape)
    rgb = np.stack([cols >> 16 & 255, cols >> 8 & 255, cols & 255], 1)
    clear = cols == -1
    hist = np.zeros((len(tiles), len(cols)), np.float32)
    np.add.at(hist, (np.arange(len(tiles))[:, None], inv), 1)
    hist[:, clear] = 0
    best, rng = None, np.random.default_rng(1)
    for trial in range(6):
        # start from two random colours: tiles near the first against tiles near the second
        s = rgb[~clear][rng.choice((~clear).sum(), 2, replace=False)]
        line = np.argmin(hist @ dist(rgb, s).astype(np.float32), 1)
        for _ in range(12):
            pals = [best_palette(rgb, hist[line == k].sum(0) + 1e-3, 15) for k in (0, 1)]
            d = np.stack([dist(rgb, p).min(1) for p in pals], 1).astype(np.float32)
            err = hist @ d
            new = np.argmin(err, 1)
            if (new == line).all():
                break
            line = new
        e = float(err.min(1).sum())
        if best is None or e < best[0]:
            best = (e, pals, line)
    e, pals, line = best
    look = np.stack([np.where(clear, 0, np.argmin(dist(rgb, p), 1) + 1) for p in pals])
    rms = np.sqrt(e / 7 / max(1, (tiles != -1).sum()))
    return pals, line, look[line[:, None], inv].astype(np.uint8), rms


def dedupe(idx):
    """Same picture up to mirroring -> (unique pictures, number per tile, flip bits per tile)."""
    seen, uniq, num, flip = {bytes(64): (0, 0)}, [np.zeros(64, np.uint8)], [], []
    for t in idx:
        if t.tobytes() not in seen:
            q = t.reshape(8, 8)
            for f, v in ((0, q), (1, q[:, ::-1]), (2, q[::-1]), (3, q[::-1, ::-1])):
                seen.setdefault(v.tobytes(), (len(uniq), f))
            uniq.append(t)
        n, f = seen[t.tobytes()]
        num.append(n)
        flip.append(f)
    return uniq, np.array(num), np.array(flip)


def stream(uses, n_steps):
    """uses: tile -> list of (first step needed, last step). Returns per tile its merged intervals."""
    out = {}
    for t, u in uses.items():
        u = sorted((max(0, a - AHEAD), min(b, n_steps)) for a, b in u)
        m = [list(u[0])]
        for a, b in u[1:]:
            if a <= m[-1][1] + 8:
                m[-1][1] = max(m[-1][1], b)
            else:
                m.append([a, b])
        out[t] = m
    return out


def reduce_tiles(uniq, num, uses_of, pal_rgb_of, n_steps):
    """Where more than 959 tiles would be needed at once, replace the least noticeable ones by lookalikes."""
    vec = np.stack([pal_rgb_of[t] for t in range(len(uniq))]).astype(np.float32).reshape(len(uniq), -1)
    remap, merged = np.arange(len(uniq)), 0
    while True:
        iv = stream(uses_of(remap), n_steps)
        load = np.zeros(n_steps + 2, int)
        for t, m in iv.items():
            if t:
                for a, b in m:
                    load[a] += 1
                    load[b + 1] -= 1
        load = np.cumsum(load)
        over = load.max() - (VRAM_TILES - 1)
        if over <= 0:
            return remap, merged, int(load.max())
        k = int(np.argmax(load))
        act = np.array([t for t, m in iv.items() if t and any(a <= k <= b for a, b in m)])
        v = vec[act]
        d = (v * v).sum(1)[:, None] + (v * v).sum(1)[None] - 2 * v @ v.T
        cnt = np.array([sum(1 for _ in u) for u in (uses_of(remap)[t] for t in act)], np.float32)
        d = np.maximum(d, 0) * cnt[:, None]
        np.fill_diagonal(d, 1e18)
        gone = set()
        for f in np.argsort(d.min(1)):
            to = int(np.argmin(d[f]))
            if f in gone or to in gone:
                continue
            gone |= {f, to}
            remap[remap == act[f]] = act[to]
            merged += 1
            over -= 1
            if over <= 0:
                break


def convert_stage(rom, s):
    y0, front, back, bg = STAGES[s]
    palram = np.zeros((2048, 3), np.uint8)
    for src, at in STAGE_INFO[s][3]:
        rom.load_pal_block(src, at, palram)

    def sections(isfront, secs):
        p = [layer(rom, s, isfront, b, a, z, palram) for b, a, z in secs]
        return np.hstack([q[0] for q in p])[y0:y0 + 192], np.hstack([q[1] for q in p])[y0:y0 + 192]

    a_rgb, a_m = sections(True, front)
    planes = []
    if back == "join":
        b_rgb, b_m = sections(False, front)
        a_rgb = np.where(a_m[..., None], a_rgb, b_rgb)
        a_m = a_m | b_m
        planes = [cells(a_rgb, a_m)]
    else:
        b_rgb, b_m = sections(False, back)
        need = (a_rgb.shape[1] - 320) // 2 + 320 + 24
        if b_rgb.shape[1] < need:
            print(f"  stage {s+1}: back layer {b_rgb.shape[1]} px, {need} wanted: repeated")
            b_rgb, b_m = np.tile(b_rgb, (1, 3, 1)), np.tile(b_m, (1, 3))
        planes = [cells(a_rgb, a_m), cells(b_rgb[:, :-(-need // 8) * 8], b_m[:, :-(-need // 8) * 8])]
    wA, wB = len(planes[0]), len(planes[1]) if len(planes) > 1 else 0
    n_steps = wA - 40

    flat = np.concatenate([p.reshape(-1, 64) for p in planes])
    ut, inv = np.unique(flat, axis=0, return_inverse=True)
    inv = inv.reshape(-1)
    pals, line, idx, rms = choose_palettes(ut)
    uniq, num, flip = dedupe(idx)
    cell_tile, cell_attr = num[inv], (line[inv] << 13 | flip[inv] << 11 | 0x8000).astype(int)
    # when is a cell on screen, in camera columns
    col = np.concatenate([np.repeat(np.arange(len(p)), 24) for p in planes])
    is_b = np.arange(len(col)) >= wA * 24
    first = np.where(is_b, 2 * (col - VIEW), col - VIEW)
    last = np.where(is_b, 2 * (col + 1) + 1, col + 1)
    first = np.maximum(first, 0)
    last = np.minimum(last, n_steps)
    rgb_of = [None] * len(uniq)
    for i in range(len(ut)):
        if rgb_of[num[i]] is None:
            full = np.vstack([[bg], pals[line[i]]]).astype(np.uint8)
            rgb_of[num[i]] = full[uniq[num[i]]]
    rgb_of[0] = np.tile(np.array(bg, np.uint8), (64, 1))

    def uses_of(remap):
        u = {}
        for t, a, b in zip(remap[cell_tile], first, last):
            u.setdefault(int(t), set()).add((int(a), int(b)))
        return u

    remap, merged, peak = reduce_tiles(uniq, num, uses_of, rgb_of, n_steps)
    iv = stream(uses_of(remap), n_steps)

    # hand out the cells: at every step the tiles that ended give theirs back
    starts, ends = {}, {}
    for t, m in iv.items():
        if t:
            for j, (a, b) in enumerate(m):
                starts.setdefault(a, []).append((t, j))
                ends.setdefault(b + 1, []).append((t, j))
    free, slot, runs, step_first, data = set(range(1, VRAM_TILES)), {}, [], [], []
    for st in range(n_steps + 1):
        for k in ends.get(st, []):
            free.add(slot[k])
        step_first.append(len(runs))
        want = starts.get(st, [])
        fr, groups = sorted(free), []
        for f in fr:
            if groups and groups[-1][-1] == f - 1:
                groups[-1].append(f)
            else:
                groups.append([f])
        # the smallest gap that takes all, else the largest ones
        fit = [g for g in groups if len(g) >= len(want)]
        order = [min(fit, key=len)] if fit else sorted(groups, key=len, reverse=True)
        i = 0
        for g in order:
            n = min(len(g), len(want) - i)
            if n <= 0:
                break
            runs.append((g[0], n, len(data)))
            for q in range(n):
                slot[want[i + q]] = g[q]
                free.discard(g[q])
                data.append(uniq[want[i + q][0]])
            i += n
        assert i == len(want)
    step_first.append(len(runs))

    words = np.zeros(len(cell_tile), int)
    for i, t in enumerate(remap[cell_tile]):
        if t:
            j = next(j for j, (a, b) in enumerate(iv[int(t)]) if a <= first[i] and last[i] <= b)
            words[i] = cell_attr[i] | slot[int(t), j]
        else:
            words[i] = 0x8000
    mapA, mapB = words[:wA * 24], words[wA * 24:]

    pal_md = []
    for k in (0, 1):
        full = np.zeros((16, 3), np.uint8)
        full[0] = bg
        full[1:] = pals[k]
        pal_md.append(rgb888_to_md(full))
    body = [b"".join(struct.pack(">H", v) for v in step_first), b"".join(struct.pack(">HHH", *r) for r in runs),
            mapA.astype(">u2").tobytes(), mapB.astype(">u2").tobytes(),
            b"".join(pack_tile_4bpp(t.reshape(8, 8)) for t in data)]
    off, offs = 64 + 8 + 20, []
    for b in body[:-1]:
        offs.append(off)
        off += len(b)
    pad = -off % 32
    offs.append(off + pad)
    blob = pal_md[0].astype(">u2").tobytes() + pal_md[1].astype(">u2").tobytes()
    blob += struct.pack(">4H5I", wA, wB, n_steps, 0, *offs) + b"".join(body[:-1]) + bytes(pad) + body[-1]
    per_step = [sum(r[1] for r in runs[step_first[i]:step_first[i + 1]]) for i in range(1, n_steps + 1)]
    print(f"Stage {s+1}: {wA*8} px, {len(uniq)} tiles ({merged} replaced), at once {peak}, colours off by {rms:.1f}, "
          f"loads per column avg {np.mean(per_step):.1f} max {max(per_step)}, {len(blob)//1024} KB")

    # preview: both planes as the machine shows them at camera 0.5x for the back
    pal_rgb = np.stack([md_to_rgb888(p) for p in pal_md])
    pic = np.zeros((192, wA * 8, 3), np.uint8)
    pic[:] = pal_rgb[0][0]
    for m, w in ((mapB, wB), (mapA, wA)):
        for i, wd in enumerate(m[:w * 24]):
            c, r = divmod(i, 24)
            if c >= wA:
                break
            t = uniq[remap[cell_tile[i + (wA * 24 if m is mapB else 0)]]].reshape(8, 8)
            t = t[:, ::-1] if wd & 0x800 else t
            t = t[::-1] if wd & 0x1000 else t
            d = pic[r * 8:r * 8 + 8, c * 8:c * 8 + 8]
            d[t != 0] = pal_rgb[wd >> 13 & 1][t[t != 0]]
    Image.fromarray(pic).save(PREVIEW / f"stage{s+1}_md.png")
    return blob, dict(stage=s + 1, name=STAGE_INFO[s][1], width=wA * 8, tiles=len(uniq), replaced=int(merged), size=len(blob))


def convert_all_stages(rom):
    PREVIEW.mkdir(parents=True, exist_ok=True)
    meta = []
    for s in range(8):
        blob, m = convert_stage(rom, s)
        (BUILD / f"stage_{s+1}.bin").write_bytes(blob)
        meta.append(m)
    (BUILD / "stages_meta.json").write_text(json.dumps(meta, indent=1))
    (BUILD / "hud_tiles.bin").write_bytes(build_arcade_font_and_hud_tiles(rom))


def build_arcade_font_and_hud_tiles(rom):
    """Extract the real Konami X-Men arcade 8x8 HUD font directly from K052109 tiles!
    Maps ASCII 32..95 (64 tiles) + 16 HUD bar/frame/icon tiles = 80 tiles total.
    """
    # Let's check exact indices in tiles0_planar.png (32 tiles per row!):
    # Row 0 (0..31): solid colors 0..15, then '0'..'9', ':' at 0x10..0x1A?
    # Wait: let's inspect exact tile indices 0x10..0x5F in tiles_px!
    # In tiles0_planar.png:
    #   Row 0 (0x00..0x1F): 0x00..0x0F = solid color bars, 0x10..0x1A = box corners?
    #   Row 1 (0x20..0x3F): 0x30..0x39 = '0'..'9', 0x3A = ':'!
    #   Row 2 (0x40..0x5F): 0x41..0x5A = 'A'..'Z'!
    # Konami literally put ASCII directly at tile code == ASCII code!!
    # Let's remap pixels so foreground is bright (indices 1..15) and background is 0 (transparent)!
    out = bytearray()
    for ch in range(32, 96):  # 64 ASCII tiles: space(32) .. '_'(95)
        if ch == 32:
            t = np.zeros((8, 8), dtype=np.uint8)
        elif (48 <= ch <= 57) or (65 <= ch <= 90):
            # Real Konami arcade font tile directly at tile index == ASCII for 0-9, A-Z!
            raw = rom.tiles_px[ch].copy()
            t = np.where(raw == 0, 0, np.where(raw <= 3, 1, np.where(raw <= 8, 2, 3))).astype(np.uint8)
        else:
            t = make_fallback_glyph(chr(ch))
        out += pack_tile_4bpp(t)

    # Extra 16 HUD tiles (indices 64..79):
    # 64: solid HUD dark panel bg (color 4)
    out += pack_tile_4bpp(np.full((8, 8), 4, dtype=np.uint8))
    # 65: HP bar empty segment (color 1 border, color 4 inside)
    bar_e = np.full((8, 8), 4, dtype=np.uint8)
    bar_e[0, :] = 1; bar_e[7, :] = 1; bar_e[:, 0] = 1
    out += pack_tile_4bpp(bar_e)
    # 66: HP bar full green/yellow segment (color 6 fill, color 7 highlight, color 1 border)
    bar_f = np.full((8, 8), 6, dtype=np.uint8)
    bar_f[0, :] = 1; bar_f[7, :] = 1; bar_f[:, 0] = 1; bar_f[1, 1:] = 7; bar_f[2, 1:] = 7
    out += pack_tile_4bpp(bar_f)
    # 67: HP bar half segment
    bar_h = bar_e.copy()
    bar_h[1:7, 1:4] = 6; bar_h[1:3, 1:4] = 7
    out += pack_tile_4bpp(bar_h)
    # 68: Boss HP bar full red segment (color 8 fill, color 9 highlight)
    bar_b = np.full((8, 8), 8, dtype=np.uint8)
    bar_b[0, :] = 1; bar_b[7, :] = 1; bar_b[:, 0] = 1; bar_b[1:3, 1:] = 9
    out += pack_tile_4bpp(bar_b)
    # 69: Mutant Power Orb icon (glowing cyan/white circle!)
    orb = np.zeros((8, 8), dtype=np.uint8)
    for y in range(8):
        for x in range(8):
            d2 = (x - 3.5) ** 2 + (y - 3.5) ** 2
            if d2 <= 2.5: orb[y, x] = 3
            elif d2 <= 6.5: orb[y, x] = 10
            elif d2 <= 11.5: orb[y, x] = 11
            elif d2 <= 14.5: orb[y, x] = 1
    out += pack_tile_4bpp(orb)
    # 70: "GO ->" arrow tile left
    arr1 = np.zeros((8, 8), dtype=np.uint8)
    arr1[3:5, 0:8] = 12; arr1[2, 0:8] = 1; arr1[5, 0:8] = 1
    out += pack_tile_4bpp(arr1)
    # 71: "GO ->" arrow tip right
    arr2 = np.zeros((8, 8), dtype=np.uint8)
    for y in range(8):
        w = 7 - abs(y - 3) * 2
        if w > 0:
            arr2[y, 0:w] = 12
    out += pack_tile_4bpp(arr2)
    # 72..75: Hardware Shadow/Highlight 32x8 oval ground shadow (4 tiles of 8x8 = 32x8 using index 15 = S&H shadow!)
    shad = np.zeros((8, 32), dtype=np.uint8)
    for y in range(8):
        for x in range(32):
            nx = (x - 15.5) / 15.0
            ny = (y - 3.5) / 3.5
            if nx * nx + ny * ny <= 1.0:
                shad[y, x] = 15  # Palette 3 index 15 = Genesis VDP hardware translucent shadow!
    for tx in range(4):
        out += pack_tile_4bpp(shad[:, tx * 8 : tx * 8 + 8])
    # 76..79: Universal hit spark 16x16 (2x2 tiles, column-major!) using bright FX colors 12(white), 13(yellow), 14(orange-red)
    spk = np.zeros((16, 16), dtype=np.uint8)
    for y in range(16):
        for x in range(16):
            dx, dy = x - 7.5, y - 7.5
            d = np.hypot(dx, dy)
            ang = abs(dx) < 2.2 or abs(dy) < 2.2 or abs(abs(dx) - abs(dy)) < 1.6
            if d < 2.8: spk[y, x] = 12
            elif d < 5.5 and ang: spk[y, x] = 13
            elif d < 7.8 and ang: spk[y, x] = 14
    for tx in range(2):
        for ty in range(2):
            out += pack_tile_4bpp(spk[ty * 8 : ty * 8 + 8, tx * 8 : tx * 8 + 8])
    return bytes(out)


def make_fallback_glyph(ch):
    """Crisp 8x8 fallback glyph for punctuation not in K052109 ASCII block."""
    g = np.zeros((8, 8), dtype=np.uint8)
    pats = {
        "!": ["...33...", "...33...", "...33...", "...33...", "...33...", "........", "...33...", "........"],
        "-": ["........", "........", "........", ".333333.", ".222222.", "........", "........", "........"],
        ".": ["........", "........", "........", "........", "........", "..33....", "..33....", "........"],
        "/": ["......3.", ".....32.", "....32..", "...32...", "..32....", ".32.....", "........", "........"],
        ":": ["........", "...33...", "...33...", "........", "...33...", "...33...", "........", "........"],
        "?": ["..3333..", ".33..33.", ".....33.", "...333..", "...33...", "........", "...33...", "........"],
        ">": [".33.....", "..33....", "...33...", "....33..", "...33...", "..33....", ".33.....", "........"],
        "<": ["....33..", "...33...", "..33....", ".33.....", "..33....", "...33...", "....33..", "........"],
        "(": ["....33..", "...33...", "..33....", "..33....", "..33....", "...33...", "....33..", "........"],
        ")": ["..33....", "...33...", "....33..", "....33..", "....33..", "...33...", "..33....", "........"],
        "+": ["........", "...33...", "...33...", ".333333.", "...33...", "...33...", "........", "........"],
        "*": ["........", ".3.33.3.", "..3333..", ".333333.", "..3333..", ".3.33.3.", "........", "........"],
        "'": ["...33...", "...33...", "..32....", "........", "........", "........", "........", "........"],
    }
    p = pats.get(ch)
    if p:
        for y, row in enumerate(p):
            for x, c in enumerate(row):
                if c != ".":
                    g[y, x] = int(c)
    return g


if __name__ == "__main__":
    PREVIEW.mkdir(parents=True, exist_ok=True)
    if len(sys.argv) > 1:  # single stages, for trying things out
        for a in sys.argv[1:]:
            convert_stage(XMenROM(), int(a) - 1)
    else:
        convert_all_stages(XMenROM())
