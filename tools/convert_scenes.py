"""Convert the arcade's story scenes: the attract intro, the opening, what happens between the stages, the ending.

record_scenes.py runs the arcade's own program and writes down, frame by frame, what it hands to the video chips. Here every
scene becomes one stream for md/render.c: which tiles go where and when, the cells of the two planes, scrolling (down to single
lines), colours and sprites. Tiles are sent ahead of time while there is room, so that a cut takes one frame, as in the arcade.
"""
import ctypes
import json
import shutil
import struct
import subprocess
import sys
from bisect import bisect_right
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from convert_audio import host_gcc
from xmen_rom import XMenROM, XOFF, YOFF, md_to_rgb888

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
REC = BUILD / "scenes"

# name, recording, first frame, end, seen in the stage (status bar on, the players walk about in it)
SCENES = [
    ("INTRO",   "a", 4, 1860, 0),       # Earth, Magneto, the villains, Wolverine, the X-Men
    ("LOGO",    "a", 1860, 2185, 0),    # what stays as the title
    ("OPENING", "b", 5, 1496, 0),       # the attack on the city, Professor X: "Go and save the city!"
    ("AFTER2",  "c1", 356, 1248, 0),    # Professor X calls; Magneto and his prisoners; the island
    ("AFTER3",  "c2", 0, 490, 1),       # Professor X appears in the rocks
    ("AFTER4",  "c3", 0, 392, 1),       # Kitty Pryde gets out of the machine
    ("AFTER4B", "c3", 396, 735, 0),     # her thanks
    ("AFTER5",  "c4", 0, 655, 1),       # Professor X in the door
    ("AFTER5B", "c4", 660, 1234, 2),    # he turns out to be Mystique
    ("FALL",    "c4", 1237, 1448, 1),    # and down into the cave
    ("AFTER6",  "c5", 302, 1288, 0),    # Professor X calls; off to Asteroid M
    ("AFTER7",  "c6", 0, 727, 1),       # Professor X is free
    ("ENDING",  "c7", 150, 5050, 0),    # Asteroid M blows up; the credits
]

# ---- video memory of the player (tiles): what a scene may use
BORDER = 1                              # 8 solid tiles: the arcade's picture is 288 wide, the rest stays black
RING = 8192                             # words of work RAM the stream is unpacked into, see md/render.c
LETTERS = 1664, 32                      # for "PRESS START" on the picture that stays
FREE = {0: [(9, 1536), (1664, 1792), (1920, 1984), (2004, 2016)],      # planes at C000 and E000, sprite list F800, scroll table FC00
        1: [(9, 960), (1228, 1536), (1680, 1792), (1920, 1984)],    # the status bar and the players' pictures stay
        2: [(9, 1032), (1036, 1072), (1228, 1536), (1664, 1792), (1920, 1984)]}
FREE_LOGO = [(9, 1536), (LETTERS[0] + LETTERS[1], 1792)]
TILES_A_FRAME = 72                      # sent ahead of time, per frame
BLANK_BYTES = 5600                      # fits in one vertical blank
RUN_COST = 40                           # what one transfer costs besides its bytes
FAR = 1 << 28
MOST_SPRITES = (66, 72, 60)             # the border takes 14 of the 80, the players the rest

rom = None


def get_rom():
    global rom
    if rom is None: rom = XMenROM()
    return rom


# ------------------------------------------------------------------ reading a recorded frame
class Frame:
    """What the video chips were told in one frame."""
    def __init__(self, row):
        self.v = row[0x2080:0x8080].astype(np.int32)
        w = row[0x1000:0x2000].reshape(-1, 2).astype(np.int32); self.pal = w[:, 0] << 8 | w[:, 1]
        r = row[0x2061:0x2080:2].astype(int) & 63
        self.base = (16 * (int(r[10]) & 7), 32 * (int(r[9]) & 3), 32 * (int(r[9]) >> 4 & 3))     # colours of fix, A, B
        self.spr_base = 32 * (int(r[9]) >> 2 & 3)
        self.pri = (int(r[3]), int(r[0]), int(r[2]))
        self.bg = 16 * (16 * (int(r[10]) >> 3 & 7))
        s = row[0:0x1000].reshape(-1, 8, 2).astype(int); s = s[:, :, 0] << 8 | s[:, :, 1]
        self.spr = [tuple(int(x) for x in t) for t in s if t[0] & 0x8000]

    def layer(self, n):
        v = self.v; o = 0x800 * n
        at, lo, hi = v[o:o + 0x800], v[0x2000 + o:0x2800 + o], v[0x4000 + o:0x4800 + o]
        col = self.base[n] + ((at & 0xF0) >> 4 if n == 0 else (at & 0x7C) >> 2)
        fy = (at >> 1 & 1) if v[0x1E80] & 2 else np.zeros(2048, np.int32)
        return lo | hi << 8 | col << 16 | fy << 24

    def scroll(self, n):
        """x of each of the 224 lines, y"""
        if n == 0: return np.zeros(224, int), 0
        v = self.v; c = v[0x1C80] >> (0 if n == 1 else 3) & 3
        b, yb = (0x1A00, 0x180C) if n == 1 else (0x3A00, 0x380C)
        y = np.arange(16, 240)
        k = b + 2 * (y & ~7) if c == 2 else b + 2 * y if c == 3 else np.full(224, b)
        return (v[k] + 256 * v[k + 1] - 6) & 511, int(v[yb])


# what the arcade never shows
MIRROR = ("AFTER4", "AFTER5", "FALL")

def mirrored(k, xs, sy):
    """The stage is 320 wide here. Beyond the arcade's 288 there is rubbish in some scenes: put the picture's edge there, turned over."""
    k = k.reshape(32, 64).copy(); done = set()
    for line in range(32, 224):
        r = int((line + 16 + sy) & 255) >> 3
        if r in done: continue
        done.add(r); a = int(xs[line]); row = k[r].copy()
        lo, hi = (112 + a) >> 3, (399 + a) >> 3
        for j in range(1, 4):
            k[r, lo - j & 63] = row[lo + j - 1 & 63] | 1 << 25
            k[r, hi + j & 63] = row[hi - j + 1 & 63] | 1 << 25
    return k.ravel()


_vis = {}
def visible(xs, sy, x0, x1, top):
    """Which of the 64 x 32 cells have a pixel in the picture."""
    key = (xs.tobytes(), sy, x0, x1, top)
    if key not in _vis:
        m = np.zeros((32, 64), bool)
        for a in np.unique(xs[top:]):
            rows = np.unique(((np.nonzero(xs[top:] == a)[0] + top + 16 + sy) & 255) >> 3)
            cols = np.unique(((np.arange(x0, x1) + a) & 511) >> 3)
            m[np.ix_(rows, cols)] = True
        if len(_vis) > 4000: _vis.clear()
        _vis[key] = m.ravel()
    return _vis[key]


# ------------------------------------------------------------------ colours
def merge_to(c, w, k):
    """Colours that change over time (n, T, 3), weights (n, T): joined two at a time until k are left. Returns groups, error."""
    n = len(c); grp = [[i] for i in range(n)]
    c = c.astype(np.float64).copy(); w = w.astype(np.float64).copy(); alive = np.ones(n, bool)
    metric = np.array([2.0, 4.0, 1.0])
    D = np.full((n, n), np.inf)
    def row(i):
        s = w[i] + w; q = np.where(s > 0, w[i] * w / np.maximum(s, 1e-9), 0)
        d = (q * (((c - c[i]) ** 2) @ metric)).sum(1) + 1e-6 * ((c - c[i]) ** 2).mean((1, 2))
        d[~alive] = np.inf; d[i] = np.inf
        return d
    for i in range(n): D[i] = row(i)
    left, err = n, 0.0
    while left > 1:
        i, j = divmod(int(np.argmin(D)), n)
        if left <= k and D[i, j] > 1e-3: break
        err += D[i, j]
        s = w[i] + w[j]; t = np.where(s > 0, w[i] / np.maximum(s, 1e-9), 0.5)[:, None]
        c[i] = c[i] * t + c[j] * (1 - t); w[i] = s; grp[i] += grp[j]; grp[j] = None
        alive[j] = False; D[j] = np.inf; D[:, j] = np.inf
        D[i] = row(i); D[:, i] = D[i]; left -= 1
    return [g for g in grp if g], err


PARTNER = (0x08CE, 0x022E, 0x02CE, 0x0C62)       # line 3, pens 10-13 where the players are seen: skin, red, yellow, blue for the second one


def rgb5(p): return np.stack([p & 31, p >> 5 & 31, p >> 10 & 31], -1)


def assign_colours(use, pals, spr_pals, hud, bg):
    """use: weights (frames, 2048), pals: (frames, 2048) words. Shares the arcade's colours out over the four lines.
    Returns lut[2048] -> (line, pen) and, per frame, 64 colours."""
    F = len(use); pick = np.unique(np.linspace(0, F - 1, min(F, 40)).astype(int))
    w = np.sqrt(np.stack([use[a:b].sum(0) for a, b in zip(pick, list(pick[1:]) + [F])]))      # a small thing counts too
    col = rgb5(pals[pick])
    pens = defaultdict(list)
    for p in np.nonzero(w.sum(0))[0]:
        if p & 15: pens[int(p) >> 4].append(int(p))
    names = sorted(pens)
    lines = [0, 1, 3] if hud else [0, 1, 2, 3]
    room = lambda members, line: 14 if line == 0 and hud != 1 else 9 if line == 3 and hud else 13 if line == 3 and any(m in spr_pals for m in members) else 15
    cost = {}
    def err(ms, k=15):
        key = (tuple(sorted(ms)), k)
        if key not in cost:
            ps = [p for m in key[0] for p in pens[m]]
            cost[key] = merge_to(col[:, ps].swapaxes(0, 1), w[:, ps].T, k)
        return cost[key]
    groups = [[n] for n in names]
    def tag(g): return any(m in spr_pals for m in g)
    while len(groups) > len(lines):
        best = min(((err(a + b)[1] - err(a)[1] - err(b)[1] , i, j) for i, a in enumerate(groups) for j, b in enumerate(groups[:i])))
        groups[best[1]] += groups[best[2]]; del groups[best[2]]
    for _ in range(4):                          # move single palettes while that helps
        moved = False
        for n in names:
            src = next(g for g in groups if n in g)
            if len(src) == 1: continue
            rest = [m for m in src if m != n]; gain = err(src)[1] - err(rest)[1]
            best = min(((err(g + [n])[1] - err(g)[1], i) for i, g in enumerate(groups) if g is not src), default=None)
            if len(groups) < len(lines): best = (0, None)
            if best and best[0] < gain - 1e-6:
                src.remove(n); moved = True
                if best[1] is None: groups.append([n])
                else: groups[best[1]].append(n)
        if not moved: break
    # which line: 3 is best without sprites (two of its pens darken and brighten), 0 gives one colour to the border
    import itertools
    while len(groups) < len(lines): groups.append([])
    order = min(itertools.permutations(range(len(lines))),
                key=lambda o: sum(err(groups[g], room(groups[g], lines[i]))[1] for i, g in enumerate(o) if groups[g]))
    lut = np.zeros((2048, 2), np.uint8); out = np.zeros((F, 64, 3)); total = 0
    seg = np.searchsorted(pick, np.arange(F), side="right") - 1
    for i, g in enumerate(order):
        ms = groups[g]
        if not ms: continue
        line = lines[i]; ps = [p for m in tuple(sorted(ms)) for p in pens[m]]
        grp, e = err(ms, room(ms, line)); total += e
        grp = sorted(grp, key=lambda q: min(ps[x] for x in q))
        for pen, q in enumerate(grp, 1):
            idx = [ps[x] for x in q]; lut[idx] = (line, pen)
            ww = w[:, idx]; none = ww.sum(1) == 0
            if none.any():                      # while nothing of it is seen: whatever comes next
                ww = ww.copy(); ww[none] = w[:, idx].sum(0)
            ww = ww[seg]; out[:, line * 16 + pen] = (rgb5(pals[:, idx]) * ww[:, :, None]).sum(1) / ww.sum(1)[:, None]
    out[:, 0] = rgb5(pals[np.arange(F), bg])
    cr = np.round(out * 7 / 31).astype(int)
    cr[out.max(2) <= 4] = 0                     # nearly black in the arcade: the next step up would be seen
    cram = (cr[:, :, 2] << 9 | cr[:, :, 1] << 5 | cr[:, :, 0] << 1).astype(np.uint16)
    if hud: cram[:, 58:62] = PARTNER
    return lut, cram, total


# ------------------------------------------------------------------ pictures
class Blocks:
    """Tiles of the planes (one each) and pieces of sprites (up to 16 tiles in a row): numbered by what they hold."""
    def __init__(self):
        self.ids = {}; self.data = []; self.n = []

    def add(self, px, n):
        b = px.tobytes()
        if b not in self.ids: self.ids[b] = len(self.data); self.data.append(px); self.n.append(n)
        return self.ids[b]


def md_tiles(px):
    """(n, 8, 8) pens -> bytes"""
    return (px[:, :, 0::2] << 4 | px[:, :, 1::2]).astype(np.uint8).tobytes()


class Converter:
    def __init__(self, blocks, hud):
        self.B = blocks; self.hud = hud; self.loose = False; self.r = get_rom(); self.tile_c = {}; self.piece_c = {}; self.obj_c = {}

    def new_shot(self, lut, loose):
        self.lut = lut; self.loose = loose; self.tile_c.clear(); self.piece_c.clear()

    def tile(self, key):
        """arcade cell -> block | flips and line in the upper bits; -2 = nothing to see"""
        if key not in self.tile_c:
            px = self.r.tiles_px[key & 0xFFFF]; col = key >> 16 & 0xFF
            if key >> 24 & 1: px = px[::-1]
            if key >> 25 & 1: px = px[:, ::-1]
            L = self.lut[col * 16:col * 16 + 16]
            q = np.where(px > 0, L[px, 1], 0).astype(np.uint8)
            if not q.any(): out = -2
            else:
                line = int(L[px[px > 0], 0].max())
                forms = [(q, 0), (q[:, ::-1], 1), (q[::-1], 2), (q[::-1, ::-1], 3)]
                b, fl = min(((f.tobytes(), i) for f, i in forms))
                arr = np.frombuffer(b, np.uint8).reshape(1, 8, 8)
                out = self.B.add(arr, 1) | (line << 13 | fl << 11) << 32
            self.tile_c[key] = out
        return self.tile_c[key]

    def pieces(self, px, line):
        """A picture of pens cut into sprites of up to 4 x 4 tiles: [(x, y, w, h, block)]"""
        H, W = px.shape; h, w = (H + 7) // 8, (W + 7) // 8
        g = np.zeros((h * 8, w * 8), np.uint8); g[:H, :W] = px
        t = g.reshape(h, 8, w, 8).swapaxes(1, 2); on = t.any((2, 3)); out = []
        while on.any():
            y, x = map(int, np.argwhere(on)[0]); best = None
            for hh in range(1, 5):
                for ww in range(1, 5):
                    if y + hh > h or x + ww > w: continue
                    f = on[y:y + hh, x:x + ww].sum()
                    val = f - hh * ww * (0.05 if self.loose else 0.5) + (0.3 if f == hh * ww else 0)
                    if best is None or val > best[0]: best = (val, hh, ww)
            _, hh, ww = best
            q = t[y:y + hh, x:x + ww].swapaxes(0, 1).reshape(-1, 8, 8)      # column by column
            out.append((x * 8, y * 8, ww, hh, self.B.add(q.copy(), hh * ww)))
            on[y:y + hh, x:x + ww] = False
        return out

    def obj(self, s, base, zoom):
        """One sprite of the arcade -> (pieces of the picture, pieces of its shadow, width, height), not mirrored"""
        w, h = 1 << (s[0] >> 8 & 3), 1 << (s[0] >> 10 & 3)
        sha = bool(s[6] >> 10 & 3); mir = s[6] >> 14; col = base + (s[6] & 31)
        key = (s[1] & 0x7FFF, w, h, zoom, sha, mir, col)
        if key in self.piece_c: return self.piece_c[key]
        k0 = key[:4] + (mir,)
        if k0 not in self.obj_c:
            b = np.zeros((h * 16, w * 16), np.uint8)
            for ty in range(h):
                for tx in range(w): b[ty * 16:ty * 16 + 16, tx * 16:tx * 16 + 16] = self.r.spr_px[(s[1] + XOFF[tx] + YOFF[ty]) & 0x7FFF]
            if mir & 1: b = np.hstack([b[:, :w * 8], b[:, :w * 8][:, ::-1]])
            if mir & 2: b = np.vstack([b[:h * 8], b[:h * 8][::-1]])
            zx, zy = zoom
            sw, sh = max(1, round(w * 1024 / max(1, zx))), max(1, round(h * 1024 / max(1, zy)))
            if (sw, sh) != (w * 16, h * 16): b = b[np.arange(sh) * h * 16 // sh][:, np.arange(sw) * w * 16 // sw]
            self.obj_c[k0] = b
        b = self.obj_c[k0]; dark = (b == 15) & sha; L = self.lut[(col & 127) * 16:(col & 127) * 16 + 16]
        px = np.where((b > 0) & ~dark, L[b, 1], 0).astype(np.uint8)
        line = int(L[b[(b > 0) & ~dark], 0].max()) if px.any() else 0
        out = (self.pieces(px, line), line, self.pieces(np.where(dark, 15, 0).astype(np.uint8), 3) if dark.any() else [], b.shape[1], b.shape[0])
        self.piece_c[key] = out
        return out


    def whole(self, S, fr, front, i, held):
        """Magnified sprites, drawn together as far as they are on the screen; as often as there is time to send them"""
        hz = held.get("whole")
        sig = tuple((s[1], x, y, zx, zy) for s, x, y, zx, zy in S)
        if hz and (hz[0] == sig or i - hz[1] < hz[2]): return hz[3]
        pic = np.zeros((4, 224, 288), np.uint8); pr = 0
        for s, x, y, zx, zy in sorted(S, key=lambda t: -(t[0][0] & 255)):
            w, h = 1 << (s[0] >> 8 & 3), 1 << (s[0] >> 10 & 3); col = fr.spr_base + (s[6] & 31) & 127
            sw, sh = max(1, round(w * 1024 / zx)), max(1, round(h * 1024 / max(1, zy)))
            px = np.zeros((h * 16, w * 16), np.uint8)
            for ty in range(h):
                for tx in range(w): px[ty * 16:ty * 16 + 16, tx * 16:tx * 16 + 16] = self.r.spr_px[(s[1] + XOFF[tx] + YOFF[ty]) & 0x7FFF]
            if s[0] >> 12 & 1: px = px[:, ::-1]
            if s[0] >> 13 & 1: px = px[::-1]
            if s[6] >> 14 & 1: px = np.hstack([px[:, :w * 8], px[:, :w * 8][:, ::-1]])
            if s[6] >> 15 & 1: px = np.vstack([px[:h * 8], px[:h * 8][::-1]])
            x0, y0 = x - sw // 2 - 112, y - sh // 2 - 16
            xx, yy = np.arange(max(0, x0), min(288, x0 + sw)), np.arange(max(0, y0), min(224, y0 + sh))
            if not len(xx) or not len(yy): continue
            b = px[(yy - y0) * h * 16 // sh][:, (xx - x0) * w * 16 // sw]
            if s[6] >> 10 & 3: b = np.where(b == 15, 0, b)
            L = self.lut[col * 16:col * 16 + 16]; line = int(L[1:, 0].max()); m = b > 0
            if (s[6] & 0xE0) >> 4 < fr.pri[front]: pr = 0x8000
            for q in range(4):
                v = pic[q][yy[0]:yy[-1] + 1, xx[0]:xx[-1] + 1]; v[m] = L[b[m], 1] if q == line else 0
        out = []; tiles = set()
        for q in range(4):
            for x, y, w, h, bl in self.pieces(pic[q], q): out.append((x + 16, y, w, h, bl, pr | q << 13)); tiles.add(bl)
        held["whole"] = (sig, i, sum(self.B.n[t] for t in tiles) / 60, out, pic.any(0) if pr else None)
        return out


# state in the arcade -> place in HERO_ANIMS of convert_sprites.py
POSES = {1: "IDLE", 2: "WALK", (0, 8): "VICTORY", (0, 9): "LOOK", (4, 5): "BACKDOWN", 3: "DROP"}


def track(row, fr, i):
    """What the player does: pose, bit 8 = looks to the left, bit 9 = no shadow; x and y of his feet in our picture"""
    from convert_sprites import HERO_ANIMS
    h = row[0x808D:0x808D + 48].astype(int); names = [n for n, _ in HERO_ANIMS]
    word = lambda i: int((h[i] << 8 | h[i + 1]) - 65536 * (h[i] >> 7))
    pose = names.index(POSES.get((int(h[2]), int(h[3]))) or POSES.get(int(h[2]), "IDLE")); z = word(32) if h[2] in (3, 4) else 0
    flip = [s[0] >> 12 & 1 for s in fr.spr if s[6] & 31 == 0]
    if not flip and i > 10: return (pose | 1 << 9, 600, 600)       # out of sight
    return (pose | (sum(flip) * 2 > len(flip)) << 8 | (z != 0) << 9, word(20) + 16, 350 - word(22) - z)


def find_cuts(frames, x0, x1, top):
    """Frames at which nearly the whole picture changes."""
    cuts = [0]; last = None
    for f, fr in enumerate(frames):
        s = set()
        for n in (1, 2):
            xs, sy = fr.scroll(n); k = fr.layer(n); vis = visible(xs, sy, x0, x1, top)
            k = k[vis]; k = k[get_rom().tiles_px[k & 0xFFFF].any((1, 2))]; s |= set((k + (n << 26)).tolist())
        if last is not None and len(s | last) > 60 and len(s & last) < 0.25 * len(s | last) and f - cuts[-1] > 6: cuts.append(f)
        last = s
    return cuts


# ------------------------------------------------------------------ a scene
def picture(name, src, start, end, mode):
    """The arcade's frames -> what each frame of ours shows: cells of the planes (block and attributes), sprites, colours, scrolling."""
    V = np.load(REC / f"{src}.npz")["v"][start:end]
    frames = [Frame(r) for r in V]
    hud = mode == 1
    x0, x1, top = (96, 416, 32) if hud else (112, 400, 0)
    cuts = find_cuts(frames, x0, x1, top); bounds = list(zip(cuts, cuts[1:] + [len(frames)]))
    r = get_rom(); hist = _hist(); B = Blocks(); C = Converter(B, hud); out = []; report = []
    for a, b in bounds:
        fs = frames[a:b]; keys = []; use = np.zeros((b - a, 2048), np.float32); spr_pals = set(); layers = set()
        for i, fr in enumerate(fs):
            K = []
            for n in range(3):
                xs, sy = fr.scroll(n); k = fr.layer(n)
                if n and name in MIRROR: k = mirrored(k, xs, sy)
                vis = visible(xs, sy, 112 if n == 0 else x0, 400 if n == 0 else x1, 48 if n == 0 and hud else top)
                hs = hist[k & 0xFFFF]; full = vis & (hs[:, 1:].sum(1) > 0)
                if n == 0: vis = full
                if full.any(): layers.add(n)
                cols = k >> 16 & 0x7F
                for c in np.unique(cols[full]): use[i, c * 16:c * 16 + 16] += hs[full & (cols == c)].sum(0)
                K.append((k, vis, xs, sy))
            S = []
            for s in fr.spr:
                if hud and s[6] & 31 == 0 or mode == 2 and s[6] & 31 == 0: continue       # the player: ours, see md/render.c
                x, y = (s[3] + 112) & 1023, (366 - s[2]) & 1023
                x -= 1024 * (x >= 768); y -= 1024 * (y >= 640)
                zy = s[4] & 1023; zx = zy if s[0] & 0x4000 else s[5] & 1023
                w, h = 16 << (s[0] >> 8 & 3), 16 << (s[0] >> 10 & 3); sw, sh = w * 64 / max(1, zx), h * 64 / max(1, zy)
                if x + sw / 2 <= x0 or x - sw / 2 >= x1 or y + sh / 2 <= 16 + top or y - sh / 2 >= 240: continue
                S.append((s, x, y, zx, zy)); c = fr.spr_base + (s[6] & 31); spr_pals.add(c)
                q = _spr_hist()[[(s[1] + XOFF[tx] + YOFF[ty]) & 0x7FFF for ty in range(h // 16) for tx in range(w // 16)]].sum(0)
                if s[6] >> 10 & 3: q = q.copy(); q[15] = 0
                use[i, c * 16:c * 16 + 16] += q * (64 / max(16, zx)) * (64 / max(16, zy))
            keys.append((K, S))
        pals = np.stack([fr.pal for fr in fs]); bgs = np.array([fr.bg for fr in fs])
        lut, cram, err = assign_colours(use, pals, spr_pals, mode, bgs)
        # which layer goes on which plane: the front one on A
        p = fs[len(fs) // 2].pri; front, back = (1, 2) if p[1] < p[2] else (2, 1); fix = 0 if 0 in layers else None
        if fix == 0 and front not in layers: front, fix = 0, None
        elif fix == 0 and back not in layers: front, back, fix = 0, front, None
        report.append((a, b - a, sorted(layers), "ABF"[0] if front == 1 else "?", round(err / (b - a) ** 0), len({c >> 4 for c in np.nonzero(use.sum(0))[0]})))
        for loose in (False, True):         # again with fewer, larger sprites if there are too many
            C.new_shot(lut, loose); done = []
            held = {}
            for i, fr in enumerate(fs):
                K, S = keys[i]; planes = []
                for n in (front, back):
                    k, vis, xs, sy = K[n]; want = np.full(2048, -1, np.int64)
                    if n in layers:
                        idx = np.nonzero(vis)[0]
                        if n == 0:                      # blank where the letters are not
                            a0 = visible(xs, sy, x0, x1, top); want[a0] = -2
                        want[idx] = [C.tile(int(q)) for q in k[idx]]
                    else: want[visible(np.zeros(224, int), 0, x0, x1, top)] = -2
                    planes.append((want, ((-96 - xs) & 1023), (sy + 16) & 255) if n in layers else (want, np.full(224, -96 & 1023), 16))
                spr = []
                if fix == 0:                            # letters in front of two full planes: sprites
                    k, vis = K[0][0], K[0][1]; todo = {}
                    for q in np.nonzero(vis)[0]:
                        t = C.tile(int(k[q]))
                        if t != -2: todo[int(q) >> 6, int(q) & 63] = t
                    key = tuple(sorted(todo.items()))
                    if key not in C.piece_c:
                        res = []
                        for line in range(4):
                            big = np.zeros((256, 512), np.uint8)
                            for (cy, cx), t in todo.items():
                                at = t >> 32
                                if at >> 13 != line: continue
                                q = B.data[t & 0xFFFFFFFF][0]
                                if at >> 11 & 1: q = q[:, ::-1]
                                if at >> 12 & 1: q = q[::-1]
                                big[cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8] = q
                            res += [(x, y, w, h, bl, line << 13 | 0x8000) for x, y, w, h, bl in C.pieces(big, line)]
                        C.piece_c[key] = res
                    spr += [(x - 96, y - 16, w, h, bl, at) for x, y, w, h, bl, at in C.piece_c[key]]
                seen = {}; BIG = [t for t in S if t[3] <= 48]
                if BIG and mode != 1:               # grown over the picture's edge and over each other: drawn as one
                    S = [t for t in S if t[3] > 48]; spr += C.whole(BIG, fr, front, i, held); cover = held["whole"][4]
                    if cover is not None:           # what lies behind isn't needed
                        for n, (want, _, _) in zip((front, back), planes):
                            _, _, xs, sy = K[n]; see = np.zeros((256, 512), bool)
                            see[((np.arange(224) + 16 + sy) & 255)[:, None], (np.arange(112, 400)[None] + xs[:, None]) & 511] = ~cover
                            want[~see.reshape(32, 8, 64, 8).any((1, 3)).ravel()] = -1
                for j, (s, x, y, zx, zy) in enumerate(sorted(S, key=lambda t: t[0][0] & 255)):
                    fx, fy = s[0] >> 12 & 1, s[0] >> 13 & 1; zoom = (zx, zy)
                    if zoom != (64, 64):                # a growing thing gets a new picture as often as there is time to send one
                        kk = (s[1] & 0x7FFF, seen.get(s[1] & 0x7FFF, 0)); seen[kk[0]] = kk[1] + 1
                        size = min(1100, (1 << (s[0] >> 8 & 3) + (s[0] >> 10 & 3)) * 4 * 4096 / max(1, zx * zy))
                        hz = held.get(kk)
                        if hz and hz[0] != zoom and i - hz[1] < size / 40: zoom = hz[0]
                        elif not hz or hz[0] != zoom: held[kk] = (zoom, i)
                    pc, line, dark, W, H = C.obj(s, fr.spr_base, zoom)
                    pr = 0x8000 if (s[6] & 0xE0) >> 4 < fr.pri[front] else 0
                    left, up = x - W // 2 - 96, y - H // 2 - 16
                    for lst, ln in ((pc, line), (dark, 3)):
                        for px, py, w, h, bl in lst:
                            qx = left + (W - px - w * 8 if fx else px); qy = up + (H - py - h * 8 if fy else py)
                            if qx + w * 8 <= x0 - 96 or qx >= x1 - 96 or qy + h * 8 <= top or qy >= 224: continue
                            spr.append((qx, qy, w, h, bl, pr | ln << 13 | fy << 12 | fx << 11))
                done.append(dict(planes=planes, spr=spr, pal=cram[i], hero=track(V[a + i], fr, a + i) if mode else None))
            if max(len(d['spr']) for d in done) <= MOST_SPRITES[mode]: break
        out += done
    return out, B, cuts, report


_h = None
def _hist():
    global _h
    if _h is None:
        t = get_rom().tiles_px.reshape(65536, 64); _h = np.stack([(t == p).sum(1) for p in range(16)], 1).astype(np.int32)
    return _h
_sh = None
def _spr_hist():
    global _sh
    if _sh is None:
        t = get_rom().spr_px.reshape(32768, 256); _sh = np.stack([(t == p).sum(1) for p in range(16)], 1).astype(np.int32)
    return _sh


# ------------------------------------------------------------------ when does which tile go where
class NoRoom(Exception): pass


class Vram:
    def __init__(self, B, regions, need, split):
        self.B = B; self.split = split; self.size = 2048; self.free = np.zeros(self.size, bool)
        for a, b in regions: self.free[a:b] = True
        self.nu = np.where(self.free, FAR, -1).astype(np.int64)     # frame at which the slot is needed next; -1 = not ours
        self.owner = np.full(self.size, -1); self.at = {}
        self.need = need                                            # block -> [(first, last)] sorted
        self.ends = defaultdict(list)
        for b, iv in need.items():
            for s, e in iv: self.ends[e].append(b)

    def next_need(self, b, f):
        iv = self.need[b]; i = bisect_right(iv, (f, FAR)) - 1
        if i >= 0 and iv[i][1] >= f: return f
        return iv[i + 1][0] if i + 1 < len(iv) else FAR

    def tick(self, f):
        for b in self.ends.get(f - 1, ()):
            if b in self.at: a = self.at[b]; self.nu[a:a + self.B.n[b]] = self.next_need(b, f)

    def place(self, n, before):
        """n slots in a row, none of them needed up to the frame `before`"""
        ok = self.nu > before
        if n == 1:                                                  # single tiles below, sprites above: room in one piece stays
            c = np.nonzero(ok[:self.split])[0]
            if not len(c): c = np.nonzero(ok)[0]
            if not len(c): return None
            return int(c[np.argmax(self.nu[c])])
        run = np.convolve(ok, np.ones(n, int), "valid") == n; c = np.nonzero(run)[0]
        if not len(c): return None
        if c[-1] >= self.split: c = c[c >= self.split]
        v = np.min(np.stack([self.nu[c + i] for i in range(n)]), 0)
        best = np.nonzero(v == v.max())[0]
        return int(c[best[-1]])

    def make_way(self, n, f):
        """No n slots in a row are left: move the fewest single tiles that are in the way"""
        one = np.array([o >= 0 and self.B.n[o] == 1 for o in self.owner]); ok = self.nu > f
        good = np.convolve(ok | (one & self.free), np.ones(n, int), "valid") == n; c = np.nonzero(good)[0]
        if not len(c): return None, []
        load = np.convolve(~ok, np.ones(n, int), "valid"); a = int(c[np.argmin(load[c])])
        out = [int(self.owner[s]) for s in range(a, a + n) if not ok[s]]
        for b in out: s = self.at.pop(b); self.owner[s] = -1; self.nu[s] = FAR
        return a, out

    def put(self, b, a, f):
        for s in range(a, a + self.B.n[b]):
            o = self.owner[s]
            if o >= 0 and o in self.at:
                p = self.at.pop(o); self.owner[p:p + self.B.n[o]] = -1; self.nu[p:p + self.B.n[o]] = FAR
        self.at[b] = a; self.owner[a:a + self.B.n[b]] = b; self.nu[a:a + self.B.n[b]] = self.next_need(b, f)


def schedule(name, pic, B, mode, split):
    F = len(pic); uses = defaultdict(list)
    def used(b, f):
        u = uses[b]
        if u and f - u[-1][1] <= 6: u[-1] = (u[-1][0], f)
        else: u.append((f, f))
    for f, p in enumerate(pic):
        s = set()
        for want, _, _ in p["planes"]: s |= set((want[want >= 0] & 0xFFFFFFFF).tolist())
        s |= {q[4] for q in p["spr"]}
        for b in s: used(int(b), f)
    vr = Vram(B, FREE_LOGO if name == "LOGO" else FREE[mode], uses, split)
    order = sorted((iv[0], b, iv[1]) for b, l in uses.items() for iv in l); ptr = 0; later = []
    cur = [np.full(2048, -1, np.int64), np.full(2048, -1, np.int64)]
    out = []; stalls = 0; stall_at = []; ident = lambda f, p: 0
    def plane_words(f):
        res = []
        for i, (want, _, _) in enumerate(pic[f]["planes"]):
            w = np.full(2048, -1, np.int64); pr = 0x8000 if i == 0 else 0
            w[want == -2] = pr
            idx = np.nonzero(want >= 0)[0]
            if len(idx):
                bl = want[idx] & 0xFFFFFFFF; w[idx] = np.array([vr.at[int(b)] for b in bl]) | want[idx] >> 32 | pr
            res.append(w)
        return res
    for f in range(F):
        vr.tick(f)
        # what this frame can't do without
        now = []
        while ptr < len(order) and order[ptr][0] <= f: later.append(order[ptr]); ptr += 1
        now = [b for s, b, e in later if b not in vr.at]; later = []
        ups = []
        todo = sorted(set(now), key=lambda b: B.n[b])
        while todo:
            b = todo.pop()
            if b in vr.at: continue
            a = vr.place(B.n[b], f)
            if a is None:
                a, moved = vr.make_way(B.n[b], f)
                if a is None: raise NoRoom(f)
                todo = moved + todo; ups = [u for u in ups if u not in moved]
            vr.put(b, a, f); ups.append(b)
        words = plane_words(f); runs = []
        for i in range(2): runs += plane_runs(cur[i], words[i], 0xC000 if i == 0 else 0xE000)
        spend = sum(2 * len(d) + RUN_COST for _, _, d in runs) + 700
        # ahead of time: whatever is needed next
        tiles = sum(B.n[b] for b in ups); q = ptr
        room = min(TILES_A_FRAME, (BLANK_BYTES - spend) // 32) - tiles; tries = 0
        while room > 0 and q < len(order) and tries < 400:
            s, b, e = order[q]; q += 1
            if b in vr.at: continue
            tries += 1
            if B.n[b] > room: break
            a = vr.place(B.n[b], s)
            if a is None: break
            vr.put(b, a, f); ups.append(b); room -= B.n[b]
        # frames that only send tiles, when a cut came too suddenly
        ups.sort(key=lambda b: vr.at[b]); chunk = []; size = 0
        first = [b for b in ups]
        total = sum(B.n[b] for b in ups) * 32 + spend
        while total > BLANK_BYTES + 1200 and first:
            part, sz = [], 0
            while first and sz + B.n[first[0]] * 32 <= BLANK_BYTES - 900: part.append(first.pop(0)); sz += B.n[part[-1]] * 32
            out.append(dict(ups=[(vr.at[b], b) for b in part], runs=[], stall=1)); total -= sz; stalls += 1; stall_at.append(f)
        spr = [(x, y, w, h, vr.at[b] | at) for x, y, w, h, b, at in pic[f]["spr"]]
        if len(spr) > MOST_SPRITES[mode]: print(f"{name}: {len(spr)} sprites at frame {f}"); spr = spr[:MOST_SPRITES[mode]]
        out.append(dict(ups=[(vr.at[b], b) for b in first], runs=runs, spr=spr, pal=pic[f]["pal"], f=f,
                        scroll=[(p[1], p[2]) for p in pic[f]["planes"]], stall=0, hud=mode == 1, track=pic[f]["hero"]))
    return out, stalls, stall_at


def plane_runs(cur, want, base):
    """The cells that change, as transfers (address, step, words): along rows or down columns, whatever is less"""
    ch = (want >= 0) & (want != cur)
    if not ch.any(): return []
    def walk(ix, step, gap):
        """ix: 2D table of cell numbers, one transfer inside a row of it"""
        res = []
        for line in ix[ch[ix].any(1)]:
            on = np.nonzero(ch[line])[0]; a = on[0]; last = a
            for x in list(on[1:]) + [None]:
                if x is None or x - last > gap:
                    c = line[a:last + 1]; res.append((base + 2 * int(c[0]), step, np.where(want[c] >= 0, want[c], np.maximum(cur[c], 0))))
                    a = x
                last = x
        return res
    g = np.arange(2048).reshape(32, 64)
    # rows that follow each other completely are one transfer
    rows, cols = walk(g, 2, 14), walk(g.T, 128, 6)
    cost = lambda r: sum(2 * len(d) + RUN_COST for _, _, d in r)
    r = rows if cost(rows) <= cost(cols) else cols
    if len(r) > 14:
        hit = np.nonzero(ch.reshape(32, 64).any(1))[0]; a, b = hit[0] * 64, hit[-1] * 64 + 64
        c = np.arange(a, b); full = [(base + 2 * int(a), 2, np.where(want[c] >= 0, want[c], np.maximum(cur[c], 0)))]
        if len(r) > 28 or cost(full) < cost(r): r = full
    for ad, step, d in r:
        c = (ad - base) // 2 + np.arange(len(d)) * (step // 2); cur[c] = d
    return r


# ------------------------------------------------------------------ the stream
def encode(recs, B, events, mode):
    """Frames as words, see scene_next() in md/render.c"""
    out = []; pal = None; scr = None; sat = np.zeros((0, 4), np.int64); hero = None
    for r in recs:
        flags = 0; body = []
        if r["stall"]: flags |= 0x80
        else:
            if pal is None or (r["pal"] != pal).any(): flags |= 1; pal = r["pal"]; body += pal.tolist()
            (xa, ya), (xb, yb) = r["scroll"]
            key = (xa.tobytes(), ya, xb.tobytes(), yb)
            if key != scr:
                scr = key
                ch = np.nonzero((np.diff(xa) != 0) | (np.diff(xb) != 0))[0] + 1; seg = [0] + ch.tolist(); ends = seg[1:] + [224]
                flags |= 2; body += [ya, yb, len(seg)]
                for a, b in zip(seg, ends): body += [b - a, int(xa[a]), int(xb[a])]
            s = np.array([(y + 128, (w - 1) << 10 | (h - 1) << 8, at, x + 128) for x, y, w, h, at in r["spr"]], np.int64).reshape(-1, 4)
            if len(s) != len(sat) or (s != sat).any():
                flags |= 4; body.append(len(s)); old = np.zeros((len(s), 4), np.int64); n = min(len(s), len(sat)); old[:n] = sat[:n]
                for c in range(4): body += ((s[:, c] - old[:, c]) & 0xFFFF).tolist()
                sat = s
            ev = events.get(r["f"], [])
            if ev: flags |= 8; body += [len(ev)] + ev
            if mode and r.get("track") is not None and r["track"] != hero: flags |= 16; hero = r["track"]; body += [v & 0xFFFF for v in hero]
        dma = []
        for a, b in r["ups"]:
            if dma and dma[-1][0] + dma[-1][1] == a: dma[-1][1] += B.n[b]; dma[-1][2] += md_tiles(B.data[b])
            else: dma.append([a, B.n[b], md_tiles(B.data[b])])
        runs = [(a * 32, 2, struct.unpack(f">{len(d) // 2}H", d)) for a, n, d in dma] + r["runs"]
        body.append(len(runs))
        for ad, step, d in runs: body += [ad, step, len(d)] + [int(v) & 0xFFFF for v in d]
        if out and flags == 0 and not runs and out[-1][1] < 60000: out[-1][1] += 1; continue
        out.append([[flags] + body, 0])
    return [[w[0][0], w[1]] + w[0][1:] for w in out]


def packer():
    import os
    lib = BUILD / ("scenelz.dll" if os.name == "nt" else "scenelz.so"); src = ROOT / "tools/scenelz.c"
    if not lib.exists() or lib.stat().st_mtime < src.stat().st_mtime:
        gcc = host_gcc(); env = dict(os.environ, PATH=str(Path(gcc).parent) + os.pathsep + os.environ["PATH"])
        subprocess.run([gcc, "-O2", "-shared", "-static-libgcc", "-o", str(lib), str(src)], check=True, env=env)
    l = ctypes.CDLL(str(lib)); l.lz_pack.restype = ctypes.c_int
    return l


def pack(words):
    l = packer(); flat = np.concatenate([np.array(w, np.uint16) for w in words]); lens = np.array([len(w) for w in words], np.int32)
    assert lens.max() < RING // 2, lens.max()
    out = np.zeros(len(flat) * 2 + len(lens) * 4 + 16, np.uint16)
    n = l.lz_pack(flat.ctypes.data_as(ctypes.c_void_p), lens.ctypes.data_as(ctypes.c_void_p), len(lens), RING, out.ctypes.data_as(ctypes.c_void_p))
    return out[:n].astype(">u2").tobytes(), len(flat) * 2, int(lens.max())


def show(recs, B, name, step=40, cols=10):
    """A strip of our pictures beside the arcade's, for the eye (build/scenes/<name>.png)"""
    from PIL import Image
    vram = np.zeros((2048, 8, 8), np.uint8); vram[BORDER:BORDER + 8] = 15; pl = [np.zeros(2048, int), np.zeros(2048, int)]; I = []
    for r in recs:
        for a, b in r["ups"]: vram[a:a + B.n[b]] = B.data[b]
        for ad, st, d in r["runs"]:
            p = 0 if ad < 0xE000 else 1; c = (ad - (0xC000, 0xE000)[p]) // 2 + np.arange(len(d)) * (st // 2); pl[p][c] = d
        if r["stall"] or r["f"] % step: continue
        I.append(render(r, vram, pl))
    while len(I) % cols: I.append(I[0] * 0)
    I = [i[::2, ::2] for i in I]
    Image.fromarray(np.vstack([np.hstack(I[i:i + cols]) for i in range(0, len(I), cols)])).save(REC / f"{name}.png")


def render(r, vram, pl):
    pal = md_to_rgb888(np.asarray(r["pal"], np.uint16)); H, W = 224, 320
    pix = np.zeros((H, W), int); dark = np.zeros((H, W), bool); lay = []
    for p in (0, 1):
        at = pl[p]; t = vram[at & 0x7FF]; t = np.where((at >> 11 & 1)[:, None, None] == 1, t[:, :, ::-1], t); t = np.where((at >> 12 & 1)[:, None, None] == 1, t[:, ::-1], t)
        q = np.where(t > 0, t + (at >> 13 & 3)[:, None, None] * 16, 0) + (at >> 15 & 1)[:, None, None] * 256
        img = q.reshape(32, 64, 8, 8).swapaxes(1, 2).reshape(256, 512); xs, sy = r["scroll"][p]
        yy = (np.arange(H) + sy) & 255; xx = (np.arange(W)[None] - xs[:, None]) & 511; lay.append(img[yy[:, None], xx])
    spr = np.zeros((H, W), int)
    for x, y, w, h, at in reversed(r["spr"]):
        t = vram[(at & 0x7FF):(at & 0x7FF) + w * h].astype(int).reshape(w, h, 8, 8).transpose(1, 2, 0, 3).reshape(h * 8, w * 8)
        if at >> 11 & 1: t = t[:, ::-1]
        if at >> 12 & 1: t = t[::-1]
        ya, xa = max(0, y), max(0, x); yb, xb = min(H, y + h * 8), min(W, x + w * 8)
        if yb <= ya or xb <= xa: continue
        t = t[ya - y:yb - y, xa - x:xb - x]; spr[ya:yb, xa:xb] = np.where(t > 0, t + (at >> 13 & 3) * 16 + (at >> 15) * 256, spr[ya:yb, xa:xb])
    op = (spr & 63) == 63; dark = op.copy(); spr = np.where(op, 0, spr)
    a, b = lay; out = np.zeros((H, W), int)
    for L, hi in ((b, 0), (a, 0), (spr, 0), (b, 1), (a, 1), (spr, 1)):
        m = ((L & 15) > 0) & (L >> 8 == hi); out = np.where(m, L & 63, out)
    rgb = pal[out]; rgb[dark] = rgb[dark] // 2
    if not r['hud']: rgb[:, :16] = rgb[:, 304:] = 0
    return rgb


BANK = {s[0]: 0 if s[0] in ("INTRO", "LOGO", "OPENING", "AFTER2", "AFTER3") else 1 for s in SCENES}      # scene_pcm0/1.bin


def sounds(src, start, end, bank):
    """What the arcade's program asks of the sound program -> frame: [1 << 8 | song (255 = silence), 2 or 3 << 8 | sample]"""
    m = json.loads((BUILD / "audio_meta.json").read_text()); ev = defaultdict(list); talk = 0
    for f, c in np.load(REC / f"{src}.npz")["snd"].tolist():
        if not start - 8 <= f < end: continue
        f = max(0, f - start)
        if c in (0, 0xF1): ev[f] = [e for e in ev[f] if e >> 8 > 1] + [1 << 8 | 255]
        elif str(c) in m["songs"]: ev[f] = [e for e in ev[f] if e >> 8 > 1] + [1 << 8 | m["songs"][str(c)]]
        elif str(c) in m["scene"][bank]:
            said = c >= 0x7E; parts = m["scene"][bank][str(c)]
            for d, i in parts: ev[f + d].append((3 if said or f >= talk else 2) << 8 | i)
            if said: talk = f + parts[-1][0] + m["sfx"][parts[-1][1]]["blocks"] // 12
    return ev


TEXT = "PRESTAFOMG12345678"


def letters(pal):
    """The arcade's own letters for "PRESS START", in the whitest colour of the picture that stays"""
    rgb = md_to_rgb888(np.asarray(pal, np.uint16)).astype(int); k = int(np.argmax(rgb.min(1) * (np.arange(64) % 16 > 0)))
    line = rgb[k & 48:(k & 48) + 16]; grey = 1 + int(np.argmin(((line[1:] - 90) ** 2).sum(1)))      # pen 9 is the letter, 6 its shadow
    out = b"".join(md_tiles(np.where(font(c) == 9, k & 15, np.where(font(c) == 6, grey, 0))[None]) for c in TEXT)
    (BUILD / "letters.bin").write_bytes(out)
    (REC / "letters.json").write_text(json.dumps(dict(text=TEXT, line=k >> 4, tile=LETTERS[0])))


def font(c): return get_rom().tiles_px[ord(c)]


def convert(args):
    i, (name, src, start, end, mode) = args
    pic, B, cuts, report = picture(name, src, start, end, mode)
    tries = []
    for split in (2048, 1350, 1200, 1050, 900, 750, 600):
        try: tries.append(schedule(name, pic, B, mode, split) + (split,))
        except NoRoom as e: print(f"{name}: no room at frame {e}, sprites from {split}"); continue
        if tries[-1][1] <= 4: break
    recs, stalls, stall_at, split = min(tries, key=lambda t: t[1])
    if "--show" in sys.argv: show(recs, B, name)
    words = encode(recs, B, sounds(src, start, end, BANK[name]), mode); data, raw, most = pack(words)
    data += b"\xff\xff"
    if name == "LOGO": letters(recs[-1]["pal"])
    (REC / f"{name}.bin").write_bytes(data)
    print(f"{name:8s} {len(pic)} frames, {len(cuts)} shots, {sum(B.n)} tiles, {raw // 1024} KB packed {len(data) // 1024} KB, longest frame {most * 2}, "
          f"late frames {stalls} at {sorted(set(stall_at))[:12]}, most sprites {max(len(p['spr']) for p in pic)}, transfers {max(len(r['runs']) + len(r['ups']) for r in recs)}")
    print("   ", report, flush=True)
    return name, len(data)


def main():
    only = [a for a in sys.argv[1:] if not a.startswith("--")]
    get_rom(); packer()
    todo = [(i, s) for i, s in enumerate(SCENES) if not only or s[0] in only]
    with ProcessPoolExecutor(min(11, len(todo))) as ex: sizes = list(ex.map(convert, todo))
    print("Scenes", sum(n for _, n in sizes) // 1024, "KB")
    pages = []; at = {}                     # each scene in one 512 KB page of the cartridge
    for n, name in sorted((((REC / f"{s[0]}.bin").stat().st_size, s[0]) for s in SCENES), reverse=True):
        p = next((i for i, q in enumerate(pages) if len(q) + n <= 0x80000), None)
        if p is None: p = len(pages); pages.append(bytearray())
        at[name] = (p, len(pages[p])); pages[p] += (REC / f"{name}.bin").read_bytes()
    for i, p in enumerate(pages): (BUILD / f"scene_page{i}.bin").write_bytes(p)
    (BUILD / "scenes_meta.json").write_text(json.dumps(dict(
        pages=len(pages), letters=json.loads((REC / "letters.json").read_text()),
        scenes=[dict(name=s[0], mode=s[4], pcm=BANK[s[0]], page=at[s[0]][0], offset=at[s[0]][1]) for s in SCENES])))
    print("Pages of the cartridge:", [len(p) // 1024 for p in pages], "KB")


if __name__ == "__main__":
    main()
