"""Convert the arcade sprites to Genesis metasprites without losing pixels.

Every animation follows its script in the 68000 ROM (table at 0x26A20). Heroes keep their own palette; the
enemies of a stage get one palette made for exactly the three types (two soldiers and the boss) that appear there,
so soldiers are stored once per stage they appear in. Identical pictures are stored once.
"""
import json
import struct
import sys
from pathlib import Path
import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM, HERO_NAMES, rgb888_to_md, md_to_rgb888, pack_tile_4bpp

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
PREVIEW = BUILD / "previews"

# Room for one picture in video memory, in tiles (must match SLOT_MAX in md/render.c)
MAX_HERO, MAX_SOLDIER, MAX_BOSS, MAX_FX0, MAX_FX1 = 78, 77, 154, 112, 64

# state -> scripts (group, animation), played one after the other
HERO_ANIMS = [
    ("IDLE", [(1, 0)]), ("WALK", [(2, 0)]), ("JUMP", [(3, 0)]), ("JUMPKICK", [(7, 10)]),
    ("ATK1", [(7, 0)]), ("ATK2", [(7, 1)]), ("ATK3", [(7, 3)]), ("HURT", [(4, 0)]),
    ("KNOCKDOWN", [(4, 3)]), ("GETUP", [(4, 9)]), ("POWER", [(6, 0)]), ("VICTORY", [(0, 8)]),
]
ENEMY_STATES = ["IDLE", "WALK", "MELEE", "RANGED", "HURT", "DOWN", "GETUP"]


def _e(melee, ranged, hurt=(4, 0), down=((4, 3),), getup=(1, 1)):
    return [[(1, 0)], [(2, 0)], [melee], [ranged], [hurt], list(down), [getup]]


# name, entity, palette block, palette line, scripts per state
ENEMY_DEFS = [
    ("SENTINEL",   18, 0x8416A, 1, _e((7, 0), (7, 2))),
    ("HEAVY",      19, 0x8416A, 3, _e((7, 0), (7, 1), down=((4, 6),))),
    ("ALLIGATOR",  21, 0x848FC, 0, _e((7, 0), (7, 1), hurt=(3, 0), down=((5, 0),))),
    ("HOVER",      25, 0x84550, 1, _e((7, 1), (5, 0), hurt=(4, 3), down=((4, 4),), getup=(1, 0))),
    ("PYRO",       35, 0x841EC, 0, _e((7, 2), (7, 0), down=((5, 0), (0, 1)))),
    ("BLOB",       37, 0x845D2, 0, _e((7, 0), (7, 1))),
    ("WENDIGO",    38, 0x8497E, 3, _e((7, 0), (7, 1))),
    ("NIMROD",     39, 0x84D68, 0, _e((7, 0), (7, 1))),
    ("WHITEQUEEN", 44, 0x851B6, 2, _e((7, 0), (7, 1), down=((4, 3), (0, 0)))),
    ("JUGGERNAUT", 40, 0x8559C, 1, _e((7, 0), (7, 1))),
    ("MONOLITH",   42, 0x858E2, 0, _e((7, 1), (7, 0))),
    ("MAGNETO",    45, 0x85BA6, 0, _e((7, 3), (7, 4))),
]
# stage -> soldier A, soldier B, boss
STAGE_TYPES = [(0, 1, 4), (1, 3, 5), (2, 0, 6), (2, 1, 7), (3, 0, 8), (0, 2, 9), (1, 3, 10), (1, 0, 11)]

# Common effects: name, entity, frames of its script, room
COMMON_FX = [("FIREBALL", 56, [0, 1, 2], MAX_FX1), ("LASER", 60, [0, 1], MAX_FX1), ("BOLT", 62, [2, 3], MAX_FX1),
             ("EXPLODE", 50, [1, 3, 5, 8, 10, 12], MAX_FX0)]
FX_PAL, FIRE_PAL = (0x85860, 3), (0x841EC, 1)  # fiery palette lines: shots and sparks, explosions

RGB_W = np.array([2, 4, 1])


class Pack:
    """Frame, piece and tile tables with de-duplication."""

    def __init__(self):
        self.frames, self.pieces, self.tiles, self.seen = [], bytearray(), bytearray(), {}

    def add(self, buf, cx, cy, limit, dur, mirror=""):
        key = (buf.tobytes(), buf.shape, cx, cy, mirror)
        if key not in self.seen:
            r = pack_picture(buf, cx, cy, limit, mirror)
            if r is None:
                return None
            pcs, tb = r
            self.seen[key] = (len(self.tiles), len(self.pieces) // 6, len(tb) // 32, len(pcs))
            self.tiles += tb
            for dx, dy, sz, t in pcs:
                self.pieces += struct.pack(">hhBB", dx, dy, sz, t)
        self.frames.append((*self.seen[key], min(255, dur)))
        return len(self.frames) - 1


def cover(ne, empty_cost):
    """Cover the used 8x8 cells with hardware sprites of up to 4x4 cells. Returns [(tx, ty, w, h)]."""
    th, tw = ne.shape
    left, taken, out = ne.copy(), np.zeros_like(ne), []
    for ty in range(th):
        for tx in range(tw):
            if not left[ty, tx]:
                continue
            best = None
            for x0 in range(max(0, tx - 3), tx + 1):
                for w in range(tx - x0 + 1, 5):
                    if x0 + w > tw:
                        break
                    for h in range(1, 5):
                        if ty + h > th or taken[ty:ty + h, x0:x0 + w].any():
                            break
                        n = int(left[ty:ty + h, x0:x0 + w].sum())
                        s = n - empty_cost * (w * h - n)
                        if best is None or s > best[0]:
                            best = (s, x0, w, h)
            _, x0, w, h = best
            taken[ty:ty + h, x0:x0 + w] = True
            left[ty:ty + h, x0:x0 + w] = False
            out.append((x0, ty, w, h))
    return out


def pack_picture(buf, cx, cy, limit, mirror=""):
    """Split a picture into hardware sprites. mirror 'h': symmetric left/right, 'hv': both; only a half or a
    quarter is stored and the rest drawn flipped. Returns (pieces, tile bytes) or None if over the limit."""
    ys, xs = np.nonzero(buf)
    if len(ys) == 0:
        return [], b""
    x0, y0, x1, y1 = int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1
    mx, my = (x0 + x1) // 2, (y0 + y1) // 2
    cand = []
    if mirror:
        if mirror == "hv":
            y1 = my
        w, h = -(-(mx - x0) // 8) * 8, -(-(y1 - y0) // 8) * 8
        g = np.zeros((h, w), np.uint8)
        g[h - (y1 - y0):, w - (mx - x0):] = buf[y0:y1, x0:mx]
        cand.append((0, g, y1 - h, mx - w))
    else:
        for ay in range(8):
            for ax in range(8):
                w, h = -(-(x1 - x0 + ax) // 8) * 8, -(-(y1 - y0 + ay) // 8) * 8
                g = np.zeros((h, w), np.uint8)
                g[ay:ay + y1 - y0, ax:ax + x1 - x0] = buf[y0:y1, x0:x1]
                cand.append((int(g.reshape(h // 8, 8, w // 8, 8).any((1, 3)).sum()), g, y0 - ay, x0 - ax))
        cand.sort(key=lambda c: c[0])
        cand = cand[:5]
    best = None
    for ec in (0.35, 0.7, 1.5, 9):
        for _, g, oy, ox in cand:
            rects = cover(g.reshape(g.shape[0] // 8, 8, g.shape[1] // 8, 8).any((1, 3)), ec)
            nt = sum(w * h for _, _, w, h in rects)
            if nt <= limit and (best is None or nt + 3 * len(rects) < best[0]):
                best = (nt + 3 * len(rects), rects, g, oy, ox)
        if best:
            break
    if best is None:
        return None
    _, rects, g, oy, ox = best
    pcs, tb = [], bytearray()
    for tx, ty, w, h in rects:
        t, dx, dy, sz = len(tb) // 32, ox + tx * 8 - cx, oy + ty * 8 - cy, (w - 1) << 2 | (h - 1)
        pcs.append((dx, dy, sz, t))
        if mirror:
            rx, ry = 2 * (mx - cx) - dx - w * 8, 2 * (my - cy) - dy - h * 8
            pcs.append((rx, dy, sz | 0x10, t))
            if mirror == "hv":
                pcs += [(dx, ry, sz | 0x20, t), (rx, ry, sz | 0x30, t)]
        for ax in range(w):
            for ay in range(h):
                tb += pack_tile_4bpp(g[(ty + ay) * 8:(ty + ay + 1) * 8, (tx + ax) * 8:(tx + ax + 1) * 8])
    return pcs, bytes(tb)


def dist(a, b):
    d = np.asarray(a)[:, None, :].astype(int) - np.asarray(b)[None].astype(int)
    return (d * d * RGB_W).sum(2)


def best_palette(cols, wts, n, fixed=()):
    """The n Genesis colours with the least weighted error for the given colours (greedy, then swaps)."""
    allc = np.array([(r * 255 // 7, g * 255 // 7, b * 255 // 7) for b in range(8) for g in range(8) for r in range(8)])
    err = dist(allc, cols).astype(float) * np.asarray(wts)[None]
    pick = [int(np.argmin(dist(allc, [c])[:, 0])) for c in fixed]
    cur = err[pick].min(0) if pick else np.full(err.shape[1], 1e18)
    while len(pick) < n:
        k = int(np.argmin(np.minimum(err, cur).sum(1)))
        pick.append(k)
        cur = np.minimum(cur, err[k])
    for _ in range(8):
        change = False
        for i in range(len(fixed), n):
            s = np.minimum(err, err[pick[:i] + pick[i + 1:]].min(0)).sum(1)
            k = int(np.argmin(s))
            if s[k] < s[pick[i]] - 1e-6:
                pick[i], change = k, True
        if not change:
            break
    return allc[pick].astype(np.uint8)


def nearest(cols, pal, first=1):
    return np.argmin(dist(cols, pal), 1).astype(np.uint8) + first


def pal_line(rom, block, line):
    pr = np.zeros((512, 3), np.uint8)
    rom.load_pal_block(block, 0, pr)
    return pr[line * 16:][:16]


def convert_all_sprites(rom):
    PREVIEW.mkdir(parents=True, exist_ok=True)
    pk, pic_cache, dropped = Pack(), {}, set()

    def picture(p, c, hero):
        if (p, c, hero) not in pic_cache:
            pic_cache[p, c, hero] = rom.render_metasprite_indexed(p, c, True, hero, 256, 256)
        return pic_cache[p, c, hero]

    def anim(entity, scripts, remap, limit, hero, name, mind=3, pick=None, mirror=""):
        """Add one animation; returns (first frame, number of frames, the frame that strikes)."""
        fr = [f for g, a in scripts for f in rom.get_anim_frames(entity, g, a, max_frames=24)]
        if pick is not None:
            fr = [fr[i] for i in pick]
        ptr = [f[1] for f in fr]  # a script that repeats itself: keep one period
        for per in range(2, len(ptr) // 2 + 1):
            if all(ptr[i] == ptr[i % per] for i in range(len(ptr))):
                fr = fr[:per]
                break
        if name.endswith("DOWN"):  # stop lying on the ground: some scripts go on and stand up
            hgt = [np.ptp(np.nonzero(picture(p, c, hero)[0].any(1))[0]) for _, p, c in fr]
            fr = fr[:next(i for i, v in enumerate(hgt) if v <= min(hgt) * 1.15) + 1]
        start, reach = len(pk.frames), []
        for d, p, c in fr:
            buf, cx, cy = picture(p, c, hero)
            if pk.add(buf if remap is None else remap[buf], cx, cy, limit, max(mind, d * 3 // 2), mirror) is None:
                dropped.add(f"{name} ({np.count_nonzero(buf)} pixels)")
                continue
            xs = np.nonzero(buf)[1]
            reach.append(int(xs.max()) - cx if len(xs) else -99)
        if not reach:
            raise SystemExit(f"{name}: no usable frame")
        return start, len(reach), next(i for i, r in enumerate(reach) if r >= max(reach) - 4)

    # Heroes, each with the exact arcade palette
    hero_md, hero_pals, hero_map = [], [], []
    for h in range(6):
        md = rgb888_to_md(rom.get_hero_palette(h))
        md[0] = md[15] = 0
        hero_md.append(md)
        hero_pals.append(md_to_rgb888(md))
        hero_map.append([anim(h, s, None, MAX_HERO, True, f"{HERO_NAMES[h]} {n}", 4) for n, s in HERO_ANIMS])

    # The heroes' power effects, in the palette of their owner
    powers = [
        anim(6, [(0, 0)], None, MAX_FX0, False, "OPTIC", 2, [2, 3, 4]),
        anim(7, [(0, 0)], None, MAX_FX0, False, "SUN", 3, [0, 1, 2, 3, 4, 6, 4, 6], "hv"),
        anim(8, [(0, 0)], None, MAX_FX0, False, "SLASH", 2, list(range(8))),
        anim(9, [(0, 0)], None, MAX_FX0, False, "TORNADO", 3, [0, 2, 4, 6]),
        anim(10, [(0, 0)], None, MAX_FX0, False, "BAMF", 3, [4, 5, 7, 9]),
        anim(11, [(0, 1)], None, MAX_FX0, False, "DOME", 3, [0, 4, 8, 12, 16], "h"),
    ]
    print(f"Heroes: {len(pk.tiles)//1024} KB")

    # One palette per stage for its three enemy types and the common effects
    src = [pal_line(rom, pa, line) for _, _, pa, line, _ in ENEMY_DEFS]
    use = []
    for _, ent, _, _, states in ENEMY_DEFS:
        n = np.zeros(16)
        for sc in states[:4]:
            for g, a in sc:
                for _, p, c in rom.get_anim_frames(ent, g, a, 6):
                    n += np.bincount(picture(p, c, False)[0].ravel(), minlength=16)
        n[0] = n[15] = 0
        use.append(n / n.sum())
    fxsrc, firesrc = pal_line(rom, *FX_PAL), pal_line(rom, *FIRE_PAL)
    n = np.zeros(16)
    for _, ent, pick, _ in COMMON_FX[3:]:
        for i in pick:
            _, p, c = rom.get_anim_frames(ent, 0, 0, 24)[i]
            n += np.bincount(picture(p, c, False)[0].ravel(), minlength=16)
    n[0] = n[15] = 0
    fxuse = n / n.sum()

    stage_pal, stage_md, enemy_map, efx_map, static_tiles, p2_luts = [], [], [], [], [], bytearray()
    for s, types in enumerate(STAGE_TYPES):
        cols, wts = [], []
        for sc, us, w in [(src[t], use[t], w) for t, w in zip(types, (1.0, 1.0, 1.6))] + [(firesrc, fxuse, 0.3)]:
            for i in range(1, 15):
                if us[i] > 0:
                    cols.append(sc[i])
                    wts.append(w * max(us[i], 0.02))
        pal = best_palette(cols, wts, 13, fixed=[(0, 0, 0), (255, 255, 255)])
        full = np.zeros((16, 3), np.uint8)
        full[1:14] = pal  # 14 and 15 are the VDP's highlight and shadow operators on this line
        md = rgb888_to_md(full)
        stage_pal.append(full)
        stage_md.append(md)
        err = np.sqrt(np.average(dist(cols, pal).min(1) / 7, weights=wts))
        row = []
        for role, t in enumerate(types):
            name, ent, _, _, states = ENEMY_DEFS[t]
            rm = np.zeros(16, np.uint8)
            rm[1:15] = nearest(src[t][1:15], pal)
            row.append([anim(ent, sc, rm, MAX_BOSS if role == 2 else MAX_SOLDIER, False, f"{name} {st}", 5)
                        for st, sc in zip(ENEMY_STATES, states)])
        enemy_map.append(row)
        rm, fm = np.zeros(16, np.uint8), np.zeros(16, np.uint8)
        rm[1:15], fm[1:15] = nearest(fxsrc[1:15], pal), nearest(firesrc[1:15], pal)
        efx_map.append([anim(e, [(0, 0)], fm if n == "EXPLODE" else rm, lim, False, n, 3, pick) for n, e, pick, lim in COMMON_FX])
        static_tiles.append(static_effects(rom, rm, pal))
        for h in range(6):
            m = np.zeros(16, np.uint8)
            m[1:15] = nearest(hero_pals[h][1:15], pal)
            p2_luts += bytes(int(m[b >> 4]) << 4 | int(m[b & 15]) for b in range(256))
        print(f"Stage {s+1}: enemy colours off by {err:.1f} of 255 on average, {len(pk.tiles)//1024} KB so far")

    p64, p32 = portraits(rom, hero_pals)
    (BUILD / "spr_tiles.bin").write_bytes(bytes(pk.tiles))
    (BUILD / "spr_pieces.bin").write_bytes(bytes(pk.pieces))
    (BUILD / "spr_frames.bin").write_bytes(b"".join(struct.pack(">IHBBBB", *f, 0) for f in pk.frames))
    (BUILD / "p2_luts.bin").write_bytes(bytes(p2_luts))
    (BUILD / "portraits_64.bin").write_bytes(p64)
    (BUILD / "portraits_32.bin").write_bytes(p32)
    (BUILD / "static_fx.bin").write_bytes(b"".join(static_tiles))
    assert len(pk.pieces) // 6 < 65536
    (BUILD / "sprites_meta.json").write_text(json.dumps(dict(
        total_frames=len(pk.frames), hero_pals_md=[[int(x) for x in p] for p in hero_md],
        stage_pal3_md=[[int(x) for x in p] for p in stage_md], hero_anim_map=hero_map, enemy_anim_map=enemy_map,
        fx_anim_map=[powers + e for e in efx_map], stage_types=STAGE_TYPES), indent=1))
    print(f"{len(pk.frames)} frames, {len(pk.seen)} pictures, {len(pk.tiles)//1024} KB, largest "
          f"{max(f[2] for f in pk.frames)} tiles, most pieces {max(f[3] for f in pk.frames)}")
    for d in sorted(dropped):
        print("  too large, frame left out:", d)
    for h in range(6):
        preview(pk, hero_map[h], hero_pals[h], f"hero{h}_md.png")
        preview(pk, [powers[h]], hero_pals[h], f"power{h}_md.png")
    for s in range(8):
        preview(pk, [a for r in enemy_map[s] for a in r] + efx_map[s], stage_pal[s], f"enemies{s+1}_md.png")


def static_effects(rom, rm, pal):
    """40 tiles per stage that stay in video memory: 3 hit sparks (3x3 cells), power orb (3x3), health kit (2x2)."""
    out = bytearray()

    def put(a, n):
        for tx in range(n):
            for ty in range(n):
                out.extend(pack_tile_4bpp(a[ty * 8:ty * 8 + 8, tx * 8:tx * 8 + 8]))

    for ent, frames in ((63, 3), (85, 1)):
        for _, p, c in rom.get_anim_frames(ent, 0, 0, frames):
            buf = rom.render_metasprite_indexed(p, c, True, False, 96, 96)[0]
            ys, xs = np.nonzero(buf)
            y0, x0 = (int(ys.min()) + int(ys.max())) // 2 - 11, (int(xs.min()) + int(xs.max())) // 2 - 11
            put(rm[buf[y0:y0 + 24, x0:x0 + 24]], 3)
    kit = ["................", "................", "......kkkk......", ".....k....k.....", ".kkkkkkkkkkkkkk.",
           "kwwwwwwwwwwwwwwk", "kwwwwwwrrwwwwwwk", "kwwwwwwrrwwwwwwk", "kwwwwrrrrrrwwwwk", "kwwwwrrrrrrwwwwk",
           "kwwwwwwrrwwwwwwk", "kwwwwwwrrwwwwwwk", "kwwwwwwwwwwwwwwk", ".kkkkkkkkkkkkkk.", "................",
           "................"]
    c = dict(zip("kwr", nearest([(0, 0, 0), (255, 255, 255), (230, 20, 20)], pal)))
    put(np.array([[c.get(x, 0) for x in r] for r in kit], np.uint8), 2)
    assert len(out) == 40 * 32
    return bytes(out)


def portraits(rom, pals):
    """The six 64x64 portraits, and half-size ones for the status bar."""
    p64, p32 = bytearray(), bytearray()
    sheet = Image.new("RGB", (384, 96))
    for h, code in enumerate([0x0640, 0x0650, 0x0680, 0x0690, 0x06C0, 0x06D0]):
        blk = rom.render_sprite_block(code, 4, 4)
        blk = np.where(blk == 15, 0, blk).astype(np.uint8)
        blk[63] = blk[20, 0]        # close the white frame, open at the bottom in the arcade's picture
        # average the colours of 2x2 pixels, then take the nearest colour of the hero's palette
        m = blk != 0
        n = m.reshape(32, 2, 32, 2).sum((1, 3))
        avg = (pals[h][blk].astype(int) * m[..., None]).reshape(32, 2, 32, 2, 3).sum((1, 3)) // np.maximum(n, 1)[..., None]
        small = np.where(n >= 2, nearest(avg.reshape(-1, 3), pals[h][1:15]).reshape(32, 32), 0).astype(np.uint8)
        for a, k, o in ((blk, 8, p64), (small, 4, p32)):
            for ty in range(k):
                for tx in range(k):
                    o += pack_tile_4bpp(a[ty * 8:ty * 8 + 8, tx * 8:tx * 8 + 8])
        sheet.paste(Image.fromarray(pals[h][blk]), (h * 64, 0))
        sheet.paste(Image.fromarray(pals[h][small]), (h * 64 + 16, 64))
    sheet.save(PREVIEW / "portraits_md.png")
    return bytes(p64), bytes(p32)


def draw_frame(pk, fid, pal, size=176):
    """Rebuild one frame from the packed data, as the Genesis would show it."""
    toff, poff, _, npc, _ = pk.frames[fid]
    im = np.zeros((size + 512, size + 512), np.uint8)
    for i in range(npc - 1, -1, -1):
        dx, dy, sz, t = struct.unpack_from(">hhBB", pk.pieces, (poff + i) * 6)
        w, h = (sz >> 2 & 3) + 1, (sz & 3) + 1
        r = np.frombuffer(bytes(pk.tiles[toff + t * 32:][:w * h * 32]), np.uint8).reshape(w, h * 8, 4)
        a = np.stack([r >> 4, r & 15], 3).reshape(w, h * 8, 8).transpose(1, 0, 2).reshape(h * 8, w * 8)
        if sz & 0x10:
            a = a[:, ::-1]
        if sz & 0x20:
            a = a[::-1]
        y, x = size + 226 + dy, size // 2 + 256 + dx
        d = im[y:y + h * 8, x:x + w * 8]
        d[a != 0] = a[a != 0]
    im = im[256:256 + size, 256:256 + size]
    rgb = pal[im].copy()
    rgb[im == 0] = (70, 70, 90)
    return rgb


def preview(pk, anims, pal, fn):
    """One line per animation, up to 16 frames."""
    im = Image.new("RGB", (16 * 88, len(anims) * 88))
    for y, (s, n, _) in enumerate(anims):
        for x in range(min(n, 16)):
            im.paste(Image.fromarray(draw_frame(pk, s + x, pal)).resize((88, 88), Image.BOX), (x * 88, y * 88))
    im.save(PREVIEW / fn)


if __name__ == "__main__":
    convert_all_sprites(XMenROM())
