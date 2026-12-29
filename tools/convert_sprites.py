"""Convert the arcade sprites to Genesis metasprites without losing pixels.

Every animation follows its script in the 68000 ROM (table at 0x26A20). Heroes keep their own palette; the
enemies share one palette line: a stage's two kinds of soldiers, or a boss, who fights alone as in the arcade and has
the line to himself. Stages with the same soldiers use the same pictures with different colours.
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

# state -> scripts (group, animation), played one after the other. Blows have the arcade's numbers: 7,0 is BLOW0
HERO_ANIMS = [
    ("IDLE", [(1, 0)]), ("WALK", [(2, 0)]), ("JUMP", [(3, 0), (3, 1), (3, 2)]), ("FLY", [(7, 12)]),
    ("BLOW0", [(7, 0)]), ("BLOW1", [(7, 1)]), ("BLOW2", [(7, 2)]), ("BLOW3", [(7, 3)]), ("BLOW6", [(7, 6)]), ("BLOW7", [(7, 7)]),
    ("BACK", [(7, 5)]), ("STOMP", [(7, 10)]), ("THROW", [(8, 0)]), ("HURT", [(4, 0)]),
    ("KNOCKDOWN", [(4, 3)]), ("GETUP", [(4, 9)]), ("POWER", [(6, 0)]), ("VICTORY", [(0, 8)]), ("WALKUP", [(2, 1)]),
    ("BACKDOWN", [(4, 5)]), ("BACKUP", [(4, 10)]),
    ("LOOK", [(0, 9)]), ("DROP", [(3, 2)]),         # only in the story scenes
]
# not everybody has every move: what stands in its place (Dazzler can throw too, but in the arcade she hardly ever gets to)
HERO_OWN = {(0, "BACK"): [(7, 4)], (1, "THROW"): [(8, 1)], (5, "THROW"): [(7, 3)],
            **{(h, "BLOW6"): [(7, 3)] for h in (0, 1)}, **{(h, "BLOW7"): [(7, 3)] for h in (0, 1, 2, 3, 5)}}
JUMP_PARTS = (10, 12, 8)        # how long the three pictures of a jump last, 1/60 s
COMBO_ANIM = {0: 4, 1: 5, 2: 6, 3: 7, 6: 8, 7: 9, 0x84: 10}     # the arcade's number of a blow -> place in HERO_ANIMS
ENEMY_STATES = ["IDLE", "WALK", "ATK1", "ATK2", "ATK3", "ATK4", "HURT", "DOWN", "GETUP", "ENTER", "POSE", "HELD"]


def _e(*attacks, hurt=(4, 0), down=((4, 3),), getup=(1, 1), enter=(1, 0), pose=(1, 0), held=(1, 0)):
    """Up to four attacks; md/enemies.c knows what each of them does. enter, pose: how a boss makes his entrance; held: in a hero's hands."""
    return [[(1, 0)], [(2, 0)]] + [[a] for a in (attacks + attacks[:1] * 4)[:4]] + [[hurt], list(down), [getup], [enter], [pose], [held]]


# name, entity, scripts per state
ENEMY_DEFS = [
    ("SENTINEL",   18, _e((7, 0), (7, 1), (7, 2), (7, 3), held=(5, 1))),
    ("HEAVY",      19, _e((7, 0), (7, 1), (1, 1), down=((4, 6),))),
    ("ALLIGATOR",  21, _e((7, 1), (7, 0), hurt=(3, 0), down=((5, 0),))),
    ("HOVER",      25, _e((7, 0), (7, 1), hurt=(4, 3), down=((4, 4),), getup=(1, 0))),
    ("PYRO",       36, _e((7, 0), (7, 1), (7, 2), (3, 1), enter=(6, 0), pose=(6, 3))),
    ("BLOB",       37, _e((7, 0), (7, 1), pose=(1, 3))),
    ("WENDIGO",    38, _e((7, 1), (7, 2), (7, 0), enter=(3, 0), pose=(3, 1))),
    ("NIMROD",     39, _e((7, 0), (7, 1), enter=(3, 0), pose=(3, 1))),
    ("WHITEQUEEN", 44, _e((7, 0), (7, 1), down=((4, 3), (0, 0)), enter=(3, 0), pose=(1, 3))),
    ("JUGGERNAUT", 41, _e((7, 0), (7, 1), pose=(1, 3))),
    ("MONOLITH",   43, _e((7, 1), (7, 2), (7, 4), enter=(3, 0), pose=(3, 1))),
    ("MAGNETO",    46, _e((7, 0), (7, 1), (7, 4), (3, 5), pose=(1, 5))),
]
# Who shares the enemies' palette line. The arcade numbers its colours: a spawn record says which one a character wears,
# and every stage loads its own block for 7-10 and 21-31, the common ones being at 0x83CF8 (0-6) and 0x83DDA (11-15).
# A group is stored once; each of its casts (a stage's soldiers, or a boss alone) has its own colours for the same pens.
# group: characters, casts; cast: (block, line) per character
_HEAVY = (0x83DDA, 0)
GROUPS = [
    ((0, 1), [[(0x83CF8, 6), _HEAVY]]),                             # stage 1
    ((0, 1), [[(0x84550, 3), _HEAVY]]),                             # stage 2
    ((0, 1), [[(0x850D2, 3), _HEAVY], [(0x8551A, 3), _HEAVY]]),     # stages 5 and 6
    ((0, 2), [[(0x848FC, 3), (0x8497E, 3)]]),                       # stage 3
    ((0, 2), [[(0x84CE6, 3), (0x84D68, 3)]]),                       # stage 4
    ((0, 3), [[(0x85860, 3), (0x858E2, 1)]]),                       # stage 7
    ((4,), [[(0x841EC, 5)]]), ((5,), [[(0x845D2, 6)]]), ((6,), [[(0x8497E, 10)]]), ((7,), [[(0x84D68, 5)]]),
    ((8,), [[(0x851B6, 7)]]), ((9,), [[(0x851B6, 10)]]), ((10,), [[(0x8559C, 7)]]), ((11,), [[(0x85BA6, 0)]]),
]
STAGE_CAST = [0, 1, 4, 5, 2, 3, 6, 14]      # numbers count the casts above in order; a boss's cast is 3 + its character
PILL, DOME = (0x83CF8, 4), (0x83DDA, 3)     # colours 4 and 14: the two things a soldier may drop

# Common effects: name, entity, frames of its script, room
COMMON_FX = [("FIREBALL", 56, [0, 1, 2], MAX_FX1), ("LASER", 60, [0, 1], MAX_FX1), ("BOLT", 62, [2, 3], MAX_FX1),
             ("EXPLODE", 50, [1, 3, 5, 8, 10, 12], MAX_FX0)]
FX_PAL, FIRE_PAL = (0x85860, 3), (0x841EC, 1)  # fiery palette lines: shots and sparks, explosions

RGB_W = np.array([2, 4, 1])


RAW, PACKED, IN_RAM = 0, 1, 2       # how a picture is stored (SprFrame.how in md/engine.h)


def pack_rows(tb):
    """A byte for each tile telling which of its 8 rows hold anything, then those rows."""
    rows = [tb[i:i + 4] for i in range(0, len(tb), 4)]
    mask = bytes(sum((any(rows[t + r]) << (7 - r)) for r in range(8)) for t in range(0, len(rows), 8))
    return mask + bytes(len(mask) & 1) + b"".join(r for r in rows if any(r))


class Pack:
    """Frame, piece and tile tables with de-duplication."""

    def __init__(self):
        self.frames, self.pieces, self.tiles, self.seen = [], bytearray(), bytearray(), {}
        self.common, self.raw = bytearray(), {}         # pictures that are kept in RAM, in the colours of the moment

    def add(self, buf, cx, cy, limit, dur, mirror="", how=RAW):
        key = (buf.tobytes(), buf.shape, cx, cy, mirror, how)
        if key not in self.seen:
            r = pack_picture(buf, cx, cy, limit, mirror)
            if r is None:
                return None
            pcs, tb = r
            store = self.common if how == IN_RAM else self.tiles
            self.seen[key] = (len(store), len(self.pieces) // 6, len(tb) // 32, len(pcs), how)
            self.raw[how == IN_RAM, len(store)] = tb
            store += pack_rows(tb) if how == PACKED else tb
            for dx, dy, sz, t in pcs:
                self.pieces += struct.pack(">hhBB", dx, dy, sz, t)
        off, pcs, nt, npc, how = self.seen[key]
        self.frames.append((off, pcs, nt, npc, min(255, dur), how))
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


MD_LEVELS = np.arange(8) * 255 // 7


def share_pens(cols, wts, n=13):
    """cols: (pens, casts, 3). Sort the pens into n groups so that one colour per group and cast loses the least.
    Returns group of each pen, colours (n, casts, 3), mean error."""
    cols, wts = np.asarray(cols, float), np.asarray(wts, float)
    k, w = len(cols), np.sqrt(RGB_W)
    x = (cols * w).reshape(k, -1)

    def quant(c):
        return MD_LEVELS[np.rint(c / 255 * 7).astype(int)]

    def far(pal):
        return ((x[:, None] - (pal * w).reshape(len(pal), -1)[None]) ** 2).sum(2)

    best, rng = None, np.random.default_rng(1)
    for trial in range(200):
        pick = [int(rng.integers(k))]       # k-means++, each group's colour being one the Genesis has
        while len(pick) < min(n, k):
            d = ((x[:, None] - x[pick][None]) ** 2).sum(2).min(1) * wts
            pick.append(int(np.argmax(d)) if trial == 0 or d.sum() == 0 else int(rng.choice(k, p=d / d.sum())))
        pal = quant(cols[pick])
        for _ in range(30):
            g, new = far(pal).argmin(1), pal.copy()
            for i in range(len(pal)):
                m = g == i
                if m.any():
                    new[i] = quant(np.average(cols[m], axis=0, weights=wts[m]))
            if (new == pal).all():
                break
            pal = new
        d = far(pal)
        e = float((d.min(1) * wts).sum())
        if best is None or e < best[0]:
            best = e, d.argmin(1), pal
    e, g, pal = best
    out = np.zeros((n, cols.shape[1], 3), np.uint8)
    out[:len(pal)] = pal
    return g, out, float(np.sqrt(e / wts.sum() / cols.shape[1] / RGB_W.sum()))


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

    def anim(entity, scripts, remap, limit, hero, name, mind=3, pick=None, mirror="", how=RAW):
        """Add one animation; returns (first frame, number of frames, the frame that strikes)."""
        fr = [f for g, a in scripts for f in rom.get_anim_frames(entity, g, a, max_frames=24)]
        if hero and name.endswith(" JUMP"):         # each part as long as it lasts in the air
            fr = []
            for (g, a), left in zip(scripts, JUMP_PARTS):
                part, left = rom.get_anim_frames(entity, g, a, max_frames=24), left // 2
                for i, (d, p, c) in enumerate(part):
                    d = min(d, left) if i + 1 < len(part) else left
                    left -= d
                    if d:
                        fr.append((d, p, c))
        if pick is not None:
            fr = [fr[i] for i in pick]
        if name == "SENTINEL HELD":                 # what comes after these is lying down
            fr = fr[:4]
        ptr = [f[1] for f in fr]  # a script that repeats itself: keep one period
        for per in range(2, len(ptr) // 2 + 1):
            if all(ptr[i] == ptr[i % per] for i in range(len(ptr))):
                fr = fr[:per]
                break
        if " ATK" in name and not hero and len({f[1] for f in fr}) > 5:     # many short pictures: every other one
            fr = [(fr[i][0] + (fr[i + 1][0] if i + 1 < len(fr) else 0), *fr[i][1:]) for i in range(0, len(fr), 2)]
        if name.endswith("DOWN"):  # stop lying on the ground: some scripts go on and stand up
            hgt = [np.ptp(np.nonzero(picture(p, c, hero)[0].any(1))[0]) for _, p, c in fr]
            fr = fr[:next(i for i, v in enumerate(hgt) if v <= min(hgt) * 1.15) + 1]
        start, reach = len(pk.frames), []
        for d, p, c in fr:
            buf, cx, cy = picture(p, c, hero)
            if pk.add(buf if remap is None else remap[buf], cx, cy, limit, max(mind, d * 2), mirror, how) is None:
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
        hero_map.append([anim(h, HERO_OWN.get((h, n), s), None, MAX_HERO, True, f"{HERO_NAMES[h]} {n}", 2, how=PACKED) for n, s in HERO_ANIMS])

    # The heroes' power effects, in the palette of their owner
    powers = [
        anim(6, [(0, 0)], None, MAX_FX0, False, "OPTIC", 2, [2, 3, 4], how=PACKED),
        anim(7, [(0, 0)], None, MAX_FX0, False, "SUN", 3, [0, 1, 2, 3, 4, 6, 4, 6], "hv", PACKED),
        anim(8, [(0, 0)], None, MAX_FX0, False, "SLASH", 2, list(range(8)), how=PACKED),
        anim(9, [(0, 0)], None, MAX_FX0, False, "TORNADO", 3, [0, 2, 4, 6], how=PACKED),
        anim(10, [(0, 0)], None, MAX_FX0, False, "BAMF", 3, [4, 5, 7, 9], how=PACKED),
        anim(11, [(0, 1)], None, MAX_FX0, False, "DOME", 3, [0, 4, 8, 12, 16], "h", PACKED),
    ]
    print(f"Heroes: {len(pk.tiles)//1024} KB")

    def usage(ent, scripts, only=None):
        n = np.zeros(16)
        for g, a in scripts:
            fr = rom.get_anim_frames(ent, g, a, 24)
            for _, p, c in ([fr[i] for i in only] if only else fr[:6]):
                n += np.bincount(picture(p, c, False)[0].ravel(), minlength=16)
        n[0] = n[15] = 0
        return n / n.sum()

    use = [usage(ent, [x for sc in states[:4] for x in sc]) for _, ent, states in ENEMY_DEFS]
    # the common effects take what the characters leave
    fxs = [(pal_line(rom, *FX_PAL), np.mean([usage(e, [(0, 0)], pick) for _, e, pick, _ in COMMON_FX[:3]], 0), 0.05),
           (pal_line(rom, *FIRE_PAL), usage(COMMON_FX[3][1], [(0, 0)], COMMON_FX[3][2]), 0.12)]
    # stored once, in the arcade's own colour numbers; the game turns them into the colours of whoever is on screen
    efx = [anim(e, [(0, 0)], None, lim, False, n, 3, pick, how=IN_RAM) for n, e, pick, lim in COMMON_FX]
    fire_from = pk.frames[efx[-1][0]][0]
    cast_pal, cast_md, cast_group, cast_types, enemy_map = [], [], [], [], []
    static_tiles, pens = [], bytearray()        # pens: per cast, the effects' and the fire's colours, then the six heroes'
    for gi, (chars, casts) in enumerate(GROUPS):
        cols, wts, who = [], [], []
        for j, t in enumerate(chars):
            pals = [pal_line(rom, *c[j]) for c in casts]
            for i in range(1, 15):
                cols.append([p[i] for p in pals])
                wts.append(max(use[t][i], 0.004))
                who.append(j)
        for k, (pal, us, w) in enumerate(fxs):
            for i in range(1, 15):
                cols.append([pal[i]] * len(casts))
                wts.append(w * max(us[i], 0.002))
                who.append(len(chars) + k)
        g, pal, err = share_pens(cols, wts)
        who, remap = np.array(who), []
        for k in range(len(chars) + len(fxs)):
            rm = np.zeros(16, np.uint8)
            rm[1:15] = g[who == k] + 1
            remap.append(rm)
        boss = chars[0] >= 4
        row = [[anim(ENEMY_DEFS[t][1], sc, remap[j], MAX_BOSS if boss else MAX_SOLDIER, False, f"{ENEMY_DEFS[t][0]} {st}", 4, how=PACKED if boss else RAW)
                for st, sc in zip(ENEMY_STATES, ENEMY_DEFS[t][2])] for j, t in enumerate(chars)]
        static_tiles.append(static_effects(rom, remap[-2], pal[:, 0]))
        for c in range(len(casts)):
            full = np.zeros((16, 3), np.uint8)
            full[1:14] = pal[:, c]  # 14 and 15 are the VDP's highlight and shadow operators on this line
            cast_pal.append(full)
            cast_md.append(rgb888_to_md(full))
            cast_group.append(gi)
            cast_types.append(list(chars) + [chars[0]] * (2 - len(chars)))
            enemy_map.append(row + row[:1] * (2 - len(row)))
            pens += bytes(remap[-2]) + bytes(remap[-1])
            for h in range(6):
                m = np.zeros(16, np.uint8)
                m[1:15] = nearest(hero_pals[h][1:15], pal[:, c])
                pens += bytes(m)
        print(f"{'+'.join(ENEMY_DEFS[t][0] for t in chars)}: colours off by {err:.1f} of 255 on average, {len(pk.tiles)//1024} KB so far")

    p64, p32 = portraits(rom, hero_pals)
    (BUILD / "spr_tiles.bin").write_bytes(bytes(pk.tiles))
    (BUILD / "spr_pieces.bin").write_bytes(bytes(pk.pieces))
    (BUILD / "spr_frames.bin").write_bytes(b"".join(struct.pack(">IHBBBB", *f) for f in pk.frames))
    (BUILD / "cast_pens.bin").write_bytes(bytes(pens))
    (BUILD / "common_fx.bin").write_bytes(bytes(pk.common))
    (BUILD / "portraits_64.bin").write_bytes(p64)
    (BUILD / "portraits_32.bin").write_bytes(p32)
    (BUILD / "static_fx.bin").write_bytes(b"".join(static_tiles))
    assert len(pk.pieces) // 6 < 65536
    (BUILD / "sprites_meta.json").write_text(json.dumps(dict(
        total_frames=len(pk.frames), hero_pals_md=[[int(x) for x in p] for p in hero_md],
        cast_pal3_md=[[int(x) for x in p] for p in cast_md], hero_anim_map=hero_map, enemy_anim_map=enemy_map,
        fx_anim_map=[powers + efx] * len(cast_pal), cast_types=cast_types, fire_from=fire_from, **combos(rom),
        cast_group=cast_group, stage_cast=STAGE_CAST), indent=1))
    print(f"{len(pk.frames)} frames, {len(pk.seen)} pictures, {len(pk.tiles)//1024} KB, largest "
          f"{max(f[2] for f in pk.frames)} tiles, most pieces {max(f[3] for f in pk.frames)}")
    for d in sorted(dropped):
        print("  too large, frame left out:", d)
    for h in range(6):
        preview(pk, hero_map[h], hero_pals[h], f"hero{h}_md.png")
        preview(pk, [powers[h]], hero_pals[h], f"power{h}_md.png")
    for c in range(len(cast_pal)):
        preview(pk, [a for r in enemy_map[c] for a in r], cast_pal[c], f"cast{c}_md.png")


def combos(rom):
    """Which blows follow each other, from the arcade's tables: by the distance (4 pixels a step), one of four series of
    three; or, with the pad held down or up at an angle, always the same one."""
    m, one = rom.rom68k, lambda b: COMBO_ANIM[b]
    dist = [list(m[rom.u32(0x27340 + h * 4):][:32]) for h in range(6)]
    series = [[[one(b) for b in m[0x27438 + h * 72 + i * 3:][:3]] for i in range(24)] for h in range(6)]
    slant = [[[one(b) for b in m[0x271FC + h * 6 + i * 3:][:3]] for i in range(2)] for h in range(6)]
    return dict(hero_dist=dist, hero_series=series, hero_slant=slant)


def static_effects(rom, rm, pal):
    """Tiles that stay in video memory: 3 hit sparks (3x3 cells); what soldiers drop: the health capsule in its two
    colours (3x2 each) and the mutant power dome (2x2). 43 tiles."""
    out = bytearray()

    def put(a, n, h=3):
        for tx in range(n):
            for ty in range(h):
                out.extend(pack_tile_4bpp(a[ty * 8:ty * 8 + 8, tx * 8:tx * 8 + 8]))

    for ent, frames in ((63, 3),):
        for _, p, c in rom.get_anim_frames(ent, 0, 0, frames):
            buf = rom.render_metasprite_indexed(p, c, True, False, 96, 96)[0]
            ys, xs = np.nonzero(buf)
            y0, x0 = (int(ys.min()) + int(ys.max())) // 2 - 11, (int(xs.min()) + int(xs.max())) // 2 - 11
            put(rm[buf[y0:y0 + 24, x0:x0 + 24]], 3)
    for ptr, src, w, h in ((0x29F16, PILL, 3, 2), (0x29F1C, PILL, 3, 2), (0x29F8E, DOME, 2, 2)):
        buf = rom.render_metasprite_indexed(ptr, 1, True, False, 96, 96)[0]
        ys, xs = np.nonzero(buf)
        g = np.zeros((h * 8, w * 8), np.uint8)
        part = buf[ys.min():ys.max() + 1, xs.min():xs.max() + 1][-h * 8:, :w * 8]
        m = np.zeros(16, np.uint8)
        m[1:16] = nearest(pal_line(rom, *src)[1:16], pal)
        x0 = (w * 8 - part.shape[1]) // 2
        g[h * 8 - part.shape[0]:, x0:x0 + part.shape[1]] = m[part]
        put(g, w, h)
    assert len(out) == 43 * 32
    return bytes(out)


def portraits(rom, pals):
    """The six 64x64 portraits, and half-size ones for the status bar."""
    p64, p32 = bytearray(), bytearray()
    sheet = Image.new("RGB", (384, 96))
    for h, code in enumerate([0x0640, 0x0650, 0x0680, 0x0690, 0x06C0, 0x06D0]):
        blk = rom.render_sprite_block(code, 4, 4)
        blk[63] = blk[20, 0]        # close the white frame, open at the bottom in the arcade's picture
        full = blk.astype(np.uint8)
        blk = np.where(blk == 15, 0, blk).astype(np.uint8)      # the status bar has no pen 15
        # average the colours of 2x2 pixels, then take the nearest colour of the hero's palette
        m = blk != 0
        n = m.reshape(32, 2, 32, 2).sum((1, 3))
        avg = (pals[h][blk].astype(int) * m[..., None]).reshape(32, 2, 32, 2, 3).sum((1, 3)) // np.maximum(n, 1)[..., None]
        small = np.where(n >= 2, nearest(avg.reshape(-1, 3), pals[h][1:15]).reshape(32, 32), 0).astype(np.uint8)
        for a, k, o in ((full, 8, p64), (small, 4, p32)):
            for ty in range(k):
                for tx in range(k):
                    o += pack_tile_4bpp(a[ty * 8:ty * 8 + 8, tx * 8:tx * 8 + 8])
        sheet.paste(Image.fromarray(pals[h][blk]), (h * 64, 0))
        sheet.paste(Image.fromarray(pals[h][small]), (h * 64 + 16, 64))
    sheet.save(PREVIEW / "portraits_md.png")
    return bytes(p64), bytes(p32)


def draw_frame(pk, fid, pal, size=176):
    """Rebuild one frame from the packed data, as the Genesis would show it."""
    toff, poff, _, npc, _, how = pk.frames[fid]
    tiles = pk.raw[how == IN_RAM, toff]
    im = np.zeros((size + 512, size + 512), np.uint8)
    for i in range(npc - 1, -1, -1):
        dx, dy, sz, t = struct.unpack_from(">hhBB", pk.pieces, (poff + i) * 6)
        w, h = (sz >> 2 & 3) + 1, (sz & 3) + 1
        r = np.frombuffer(tiles[t * 32:][:w * h * 32], np.uint8).reshape(w, h * 8, 4)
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
