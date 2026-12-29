"""Convert the arcade's sound: effects and voices, and its own music.

The music is not written down here: tools/soundlog.c runs the arcade board's sound program (Z80) and records what it sends
to its two sound chips. The YM2151 part (five voices) becomes YM2612 register writes; the sample part is shared out over
the three music streams of the Genesis driver (see z80driver.py): one for drums, two for instruments that need any pitch."""
import json
import math
import shutil
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM
import z80driver

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
LOGS = BUILD / "soundlog"
RATE = z80driver.RATE
FPS = 59.9227

# Curated real K054539 arcade SFX & iconic voice clips from 065-a06.1f + Z80 directory (0x3F5F..0x4C00)
# Format: (sfx_id, name, pcm_addr, stype, src_rate, max_sec)
ARCADE_SAMPLES = [
    (0,  "PUNCH",       0x000000, 0x08, 42000, 0.35),  # Crisp arcade melee hit impact
    (1,  "HEAVY_HIT",   0x00247F, 0x08, 36000, 0.45),  # Heavy combo finisher impact
    (2,  "SWING",       0x0549AA, 0x08, 39750, 0.22),  # Fast punch/claw whoosh
    (3,  "EXPLODE",     0x0146F9, 0x08, 36000, 0.55),  # Sentinel explosion / crash
    (4,  "MUTANT_PWR",  0x08373A, 0x08, 27000, 0.95),  # Mutant power energy blast
    (5,  "LASER",       0x052FC2, 0x08, 40500, 0.35),  # Optic blast / Sentinel laser
    (6,  "HURT",        0x0048D5, 0x08, 44000, 0.35),  # Impact / knockback grunt
    (7,  "PICKUP",      0x09E1A9, 0x08, 25157, 0.32),  # Orb / health pickup chime
    (8,  "SELECT",      0x09F2A0, 0x08, 31720, 0.16),  # Menu / hero select confirm
    (9,  "JUMP",        0x04FFD7, 0x08, 39000, 0.25),  # Jump / dash whoosh
    (10, "BOSS_ROAR",   0x086EDF, 0x08, 27000, 1.35),  # Boss / Wendigo / Colossus roar
    # Voices: addresses and pitch as the arcade's sound program plays them, words checked with speech recognition.
    # Several addresses are said one after the other
    (11, "VOX_WELCOME", (0x15E40A, 0x160FBC), 0x08, 19999, 1.30),   # "Welcome! To die!" (Magneto)
    (12, "VOX_LAUGH",   0x14EC19, 0x08, 19999, 2.05),  # evil laughter, for the other bosses
    (13, "VOX_XMEN",    0x1844B9, 0x08, 19500, 1.15),  # "X-Men!"
    (14, "VOX_KO",      0x0BC4C1, 0x08, 15000, 1.15),  # a boss goes down
    (15, "VOX_NICE",    0x108332, 0x08, 20062, 0.75),  # "Nice job!"
    (16, "VOX_CYCLOPS", 0x0C0000, 0x08, 19999, 0.65),  # the heroes' names, in the order of HERO_*
    (17, "VOX_COLOSSUS", 0x0C192D, 0x08, 19999, 0.70),
    (18, "VOX_WOLVERINE", 0x0C3445, 0x08, 19999, 0.86),
    (19, "VOX_STORM",   0x0C5556, 0x08, 19999, 0.64),
    (20, "VOX_NIGHTCRAWLER", 0x0C6DF8, 0x08, 19999, 0.81),
    (21, "VOX_DAZZLER", 0x0C8D36, 0x08, 19999, 0.70),
]

# name, number of the song in the arcade's sound program, frames until it repeats (0 = plays once)
SONGS = [
    ("TITLE", 0xE7, 0), ("INTRO", 0xE2, 3197), ("SELECT", 0xDB, 2356),
    ("STAGE1", 0xD0, 3417), ("STAGE2", 0xD1, 3700), ("STAGE3", 0xD2, 3418), ("STAGE4", 0xD3, 3416),
    ("STAGE5", 0xD4, 3101), ("STAGE6", 0xD5, 4069), ("STAGE7", 0xD6, 2640), ("STAGE8", 0xD7, 1885),
    ("BOSS", 0xD8, 2065), ("CLEAR", 0xD9, 0), ("ENDING", 0xE5, 3735),
]
# loudest value of each stream; together they stay inside 8 bits, so nothing ever clips
PEAK_DRUM, PEAK_TONE, PEAK_SFX = 45, 20, 42
FM_QUIETER = 3          # steps of 0.75 dB, to sit right beside the samples

DPCM = np.array([0, 1, 2, 4, 8, 16, 32, 64, -128, -64, -32, -16, -8, -4, -2, -1], np.float64)


# ---------------------------------------------------------------- samples
def raw_len(pcm, a, ty):
    if ty == 8: return (pcm.find(b"\x88", a) - a) * 2
    return pcm.find(b"\x80", a) - a


def decode(pcm, a, ty, n):
    """n samples from the arcade's sample chip (8-bit, or 4-bit differences)."""
    if ty == 8:
        raw = np.frombuffer(pcm, np.uint8, (n + 1) // 2, a)
        d = DPCM[np.stack([raw & 15, raw >> 4], 1).reshape(-1)[:n]]
        out, acc = np.empty(n), 0.0
        for i, v in enumerate(d):
            acc = min(127.0, max(-128.0, acc * 0.9995 + v)); out[i] = acc
        return out - out.mean()
    return np.frombuffer(pcm, np.int8, n, a).astype(float)


def resample(x, src_rate, dst_rate):
    if dst_rate < src_rate:         # take away what the lower rate can't hold
        fc = 0.46 * dst_rate / src_rate
        k = np.arange(-24, 25)
        h = 2 * fc * np.sinc(2 * fc * k) * np.hamming(49)
        x = np.convolve(np.pad(x, 24), h / h.sum(), "valid")
    n = max(16, int(len(x) * dst_rate / src_rate))
    return np.interp(np.arange(n) * src_rate / dst_rate, np.arange(len(x)), x)


def fade(x, n):
    n = min(n, len(x) // 2)
    x = x.copy()
    x[-n:] *= np.linspace(1, 0, n)
    return x


class Bank:
    """Samples packed so that none crosses a 32 KB line; every one is followed by silence."""
    def __init__(self):
        self.pages = []

    def add(self, b):
        assert len(b) <= 32768, len(b)
        for i, p in enumerate(self.pages):
            if len(p) + len(b) <= 32768: break
        else:
            i, p = len(self.pages), bytearray(); self.pages.append(p)
        off = len(p); p += b
        return i, off

    def data(self):
        return b"".join(bytes(p) + bytes(32768 - len(p)) for p in self.pages[:-1]) + bytes(self.pages[-1])


# ---------------------------------------------------------------- the arcade's sound program
def host_gcc():
    for c in (shutil.which("gcc"), shutil.which("clang"),):
        if c and Path(c).exists(): return c
    raise SystemExit("A C compiler for this computer is needed to run the arcade's sound program (gcc)")


def record(rom):
    LOGS.mkdir(parents=True, exist_ok=True)
    exe = LOGS / "soundlog.exe"
    subprocess.run([host_gcc(), "-O2", "-w", "-o", str(exe), str(ROOT / "tools/soundlog.c")], check=True)
    (LOGS / "z80.bin").write_bytes(rom.z80); (LOGS / "pcm.bin").write_bytes(rom.pcm)
    run = [subprocess.Popen([str(exe), str(LOGS / "z80.bin"), str(LOGS / "pcm.bin"),
                             str(int((2 * loop / FPS if loop else 20) + 40)), str(code), "0", str(LOGS / name)]) for name, code, loop in SONGS]
    assert all(p.wait() == 0 for p in run)


def load(name):
    """Events by frame; the song was asked for at 1.0 s.
    (0, register, value), (1, voice, 0, address, pitch, volume, pan, type, flags, loop address), (2, voice, 0)"""
    d = (LOGS / name).read_bytes(); i = 0; out = defaultdict(list); last = 0
    while i < len(d):
        t, k, a, v, _ = struct.unpack_from("<IBBBB", d, i); i += 8
        ex = ()
        if k == 1: ex = struct.unpack_from("<IIBBBBI", d, i); i += 16
        if t < 16000 or k > 2: continue
        f = int((t / 16000 - 1) * FPS)
        out[f].append((k, a, v if k == 0 else 0) + ex); last = f
    return out, last


# ---------------------------------------------------------------- YM2151 -> YM2612
CARRIERS = [8, 8, 8, 8, 10, 14, 14, 15]         # operators in the order M1, C1, M2, C2 as bits 0-3
SLOT = {0: 0, 1: 2, 2: 1, 3: 3}                 # register row (M1, M2, C1, C2) -> bit above
DT2 = [1.0, 1.414, 1.581, 1.732]
PMS51, PMS12 = [0, 5, 10, 20, 50, 100, 400, 700], [0, 3.4, 6.7, 10, 14, 20, 40, 80]
LFO12 = [3.82, 5.33, 5.77, 6.11, 6.6, 9.23, 46, 69]


class FM:
    def __init__(self):
        self.r = {}; self.out = {}; self.pmd = 0; self.w = []

    def put(self, port, reg, val):
        if self.out.get((port, reg)) != val:
            self.out[port, reg] = val; self.w.append((port, reg, val))

    def level(self, ch):
        con = self.r.get(0x20 + ch, 0) & 7
        for row in range(4):
            tl = self.r.get(0x60 + row * 8 + ch)
            if tl is None: continue
            tl &= 127
            if CARRIERS[con] >> SLOT[row] & 1: tl = min(127, tl + FM_QUIETER)
            self.put(ch // 3, 0x40 + row * 4 + ch % 3, tl)

    def pan(self, ch):
        v = self.r.get(0x20 + ch, 0xC0); s = self.r.get(0x38 + ch, 0)
        cents = PMS51[s >> 4 & 7] * self.pmd / 127
        p = min(range(8), key=lambda i: abs(PMS12[i] - cents))
        self.put(ch // 3, 0xB4 + ch % 3, (v >> 7 & 1) << 6 | (v >> 6 & 1) << 7 | p)

    def pitch(self, ch):
        kc, kf = self.r.get(0x28 + ch), self.r.get(0x30 + ch, 0) >> 2
        if kc is None: return
        note = (kc & 15) - ((kc & 15) >> 2)
        f = 440 * 2 ** (((kc >> 4 & 7) * 12 + note - 56 + kf / 64) / 12) * 4 / 3.579545
        blk = 0
        while (fn := 144 * f * 2 ** 20 / 7670454 / 2 ** (blk - 1)) >= 1536 and blk < 7: blk += 1
        fn = min(2047, round(fn))
        p, c = ch // 3, ch % 3
        if (self.out.get((p, 0xA4 + c)), self.out.get((p, 0xA0 + c))) != (blk << 3 | fn >> 8, fn & 255):
            self.set_pitch(p, c, blk << 3 | fn >> 8, fn & 255)

    def set_pitch(self, p, c, hi, lo):          # always both, the high part first
        self.out[p, 0xA4 + c], self.out[p, 0xA0 + c] = hi, lo
        self.w += [(p, 0xA4 + c, hi), (p, 0xA0 + c, lo)]

    def restore(self, regs):
        for (p, r), v in regs.items():
            if self.out.get((p, r)) == v: continue
            if r & 0xF0 == 0xA0: self.set_pitch(p, r & 3, regs[p, 0xA4 + (r & 3)], regs[p, 0xA0 + (r & 3)])
            else: self.put(p, r, v)

    def write(self, reg, v):
        if reg == 8:
            ch = v & 7
            if ch < 5:
                on = v >> 3 & 15                # M1 C1 M2 C2, the same order as the YM2612's operators 1-4
                self.w.append((0, 0x28, on << 4 | (ch + 1 if ch > 2 else ch)))
            return
        if reg == 0x19:
            if v & 0x80:
                self.pmd = v & 127
                for ch in range(5): self.pan(ch)
            return
        if reg == 0x18:
            hz = (16 + (v & 15)) / 31 * 52.9 * 2.0 ** ((v >> 4) - 15) * 4 / 3.579545
            self.put(0, 0x22, 8 | min(range(8), key=lambda i: abs(math.log(LFO12[i] / hz))))
            return
        if reg < 0x20 or (reg & 7) > 4: return
        self.r[reg] = v
        ch, p, c, row = reg & 7, (reg & 7) // 3, (reg & 7) % 3, (reg >> 3 & 3) * 4
        g = reg & 0xE0
        if reg < 0x28:
            self.put(p, 0xB0 + c, v & 0x3F); self.level(ch); self.pan(ch)
        elif reg < 0x38: self.pitch(ch)
        elif reg < 0x40: self.pan(ch)
        elif g in (0x40, 0xC0):
            a, d2 = self.r.get(0x40 + row * 2 + ch, 0), self.r.get(0xC0 + row * 2 + ch, 0)
            m2 = ((a & 15) or 0.5) * DT2[d2 >> 6]
            self.put(p, 0x30 + row + c, (a & 0x70) | (0 if m2 < 0.75 else min(15, round(m2))))
            if g == 0xC0: self.put(p, 0x70 + row + c, v & 31)
        elif g == 0x60: self.level(ch)
        elif g == 0x80: self.put(p, 0x50 + row + c, v & 0xDF)
        elif g == 0xA0: self.put(p, 0x60 + row + c, v & 0x1F)
        elif g == 0xE0: self.put(p, 0x80 + row + c, v)


def convert_song(args):
    """One song: per frame the YM2612 writes and the sample notes (still by arcade address)."""
    name, _, loop = args
    ev, last = load(name)
    start, end = None, last + 2
    if loop:                                    # the first moment from which the song repeats itself
        def sig(f): return {(e[0], e[1], e[2]) + e[3:5] for e in ev.get(f, ()) if e[0] == 1 or (e[0] == 0 and e[1] == 8 and e[2] & 0x78)}
        miss = [f for f in range(1500) if not sig(f) <= sig(f + loop) | sig(f + loop - 1) | sig(f + loop + 1)]
        start = miss[-1] + 1 if miss else 0
        end = start + loop
    fm, frames, notes, at_start, voice = FM(), [], [], None, {}
    for f in range(end):
        if f == start: at_start = dict(fm.out)
        fm.w = []
        for e in ev.get(f, ()):
            if e[0] == 0: fm.write(e[1], e[2])
            elif e[0] == 2:
                if e[1] in voice: voice.pop(e[1])["end"] = f
            else:
                _, ch, _, a, pitch, vol, _, ty, fl, lp = e
                if ch in voice: voice.pop(ch)["end"] = f
                if ty & 0x20 or vol >= 0x58: continue   # played backwards, or not to be heard
                voice[ch] = dict(f=f, a=a, ty=ty & 12, pitch=pitch, vol=vol, loop=lp if fl & 1 else 0, end=end)
                notes.append(voice[ch])
        if loop and f == end - 1: fm.restore(at_start)  # as the start of the repeat expects them
        frames.append(fm.w)
    return name, start, end, frames, notes


def main():
    rom = XMenROM(); pcm = rom.pcm
    record(rom)
    with ProcessPoolExecutor(7) as ex: songs = list(ex.map(convert_song, SONGS))

    # ---- which samples are drums (always the same pitch), which are instruments
    use = defaultdict(list)
    for *_, notes in songs:
        for n in notes:
            full = raw_len(pcm, n["a"], n["ty"])
            n["src"] = n["pitch"] / 65536 * 48000
            n["sec"] = min((n["end"] - n["f"]) / FPS, 9 if n["loop"] else full / n["src"])
            if full > 40: use[n["a"], n["ty"]].append(n)
    lin = lambda v: 10 ** (-36 * v / 64 / 20)
    bank, table, by_note = Bank(), [], {}

    def store(x, signed=True):
        b = x.astype(np.int8).tobytes() + bytes(48) if signed else (x + 128).astype(np.uint8).tobytes() + b"\x80" * 48
        return bank.add(b) + (len(x),)

    # effects first: they keep their numbers. Pressed together a little: more body in few bits
    for _, name, addr, sty, rate, sec in ARCADE_SAMPLES:
        ty = 8 if sty & 8 else 0
        x = np.concatenate([decode(pcm, a, ty, min(int(sec * rate), raw_len(pcm, a, ty))) for a in (addr if isinstance(addr, tuple) else (addr,))])
        x = fade(resample(x, rate, RATE), 200)
        x = np.tanh(x / np.abs(x).max() * 2.2) / np.tanh(2.2)
        p, o, n = store(np.round(x * PEAK_SFX))
        table.append((p, o, (n + 15) // 16, 0, 1))
    n_sfx = len(table)

    drums = {k for k, v in use.items() if len({n["pitch"] for n in v}) <= 2}
    # loudness: the usual volume of each sample, evened out a little (quiet hats would vanish in 8 bits)
    base = {k: Counter(n["vol"] for n in v).most_common(1)[0][0] for k, v in use.items()}
    wave, peak = {}, {}
    for k, v in use.items():
        n = raw_len(pcm, *k)
        if not v[0]["loop"]: n = min(n, int(max(x["sec"] * x["src"] for x in v)) + 8)
        w = decode(pcm, *k, n)
        if v[0]["loop"]:                        # write the repeats out, as long as a note lasts (2.5 s at most)
            back = len(w) - (v[0]["loop"] - k[0])
            if 16 <= back <= len(w):
                need = int(min(2.5, max(x["sec"] for x in v)) * max(x["src"] for x in v))
                while len(w) < need: w = np.concatenate([w, w[-back:]])
        wave[k], peak[k] = w, np.abs(w).max() * lin(base[k])
    top = {True: max(peak[k] for k in drums), False: np.percentile([peak[k] for k in use if k not in drums], 80)}
    stored, shape = {}, {}
    for k, v in use.items():
        dr = k in drums
        amp = (PEAK_DRUM if dr else PEAK_TONE) * min(1, (peak[k] / top[dr]) ** 0.6)
        rates = sorted(x["src"] for x in v)
        r0 = max(rates[len(rates) // 2], rates[-1] / 2.9)
        for pitch in (sorted({x["pitch"] for x in v}) if dr else [None]):
            x = resample(wave[k], pitch / 65536 * 48000 if dr else r0, RATE)[:32000]
            x = fade(x, 160)
            x = np.round(x / np.abs(x).max() * amp)
            heard = np.nonzero(np.abs(x) > 1)[0]    # no room for what 8 bits can't tell from silence
            x = x[:heard[-1] + 1] if len(heard) else x[:16]
            if dr: shape[k + (pitch,)] = x
            else: stored[k + (pitch,)] = store(x) + (r0,)

    held = Counter()                            # how many frames a drum is ever left to sound
    def drum(keys):
        """One drum, or several hit together, mixed beforehand; no longer than it is ever heard."""
        if keys not in stored:
            x = np.zeros(max(len(shape[k]) for k in keys))
            for k in keys: x[:len(shape[k])] += shape[k]
            x = PEAK_DRUM * np.tanh(x / PEAK_DRUM)
            stored[keys] = store(np.round(fade(x[:int((min(held[keys], 27) + 1.5) * RATE / FPS)], 700)), False)
        return stored[keys]

    def drum_side(k):
        """A drum for one of the instrument streams, when the drum stream is taken."""
        if (k, 1) not in stored:
            x = PEAK_TONE * np.tanh(shape[k] / PEAK_TONE)
            stored[k, 1] = store(np.round(fade(x[:int((min(held[k, 1], 24) + 1.5) * RATE / FPS)], 300)))
        return stored[k, 1]

    def note_id(e):
        if e not in by_note: by_note[e] = len(table); table.append(e)
        return by_note[e]
    silent = note_id((0, 0, 0, 0, 1))

    # ---- share the notes out over the streams, frame by frame
    codes, blob, meta, dropped, total = {}, bytearray(), [], Counter(), Counter()
    plan = []
    for name, start, end, frames, notes in songs:
        trig = defaultdict(dict); busy = [None] * 3; by_f = defaultdict(list)
        for n in notes:
            k = n["a"], n["ty"]
            if k not in use: continue
            n["drum"] = k in drums
            n["loud"] = peak[k] / lin(base[k]) * lin(n["vol"])
            by_f[n["f"]].append(n)
        for f in range(end):
            def worth(s):
                m = busy[s]
                if not m or f - m["f"] >= m["sec"] * FPS: return 0
                return m["loud"] * max(0.1, 1 - (f - m["f"]) / FPS / min(max(m["sec"], 0.05), 0.5))
            here = by_f.get(f, ())
            hits = sorted((n for n in here if n["drum"]), key=lambda n: -n["loud"])
            total[True] += len(hits)
            if hits and worth(0) <= sum(n["loud"] for n in hits):
                m = busy[0]
                if m and f - m["f"] < m["sec"] * FPS * 0.6 and f > m["f"] and worth(1) == 0 and hits[0]["loud"] < 0.6 * m["loud"]:
                    pass                        # a small one on top of a big one that still sounds: beside it, below
                else:
                    keep = [n for n in hits if n["loud"] > 0.25 * hits[0]["loud"]][:2]
                    trig[f][0] = drum, tuple(sorted({(n["a"], n["ty"], n["pitch"]) for n in keep})); busy[0] = hits[0]
                    dropped[True] += len(hits) - len(keep); hits = []
            for n in hits[1:]: dropped[True] += 1
            for n in hits[:1]:
                s = min((1, 2), key=worth)
                if worth(s) > 0: dropped[True] += 1; continue
                trig[f][s] = drum_side, (n["a"], n["ty"], n["pitch"]); busy[s] = n
            for n in sorted((n for n in here if not n["drum"]), key=lambda n: -n["loud"]):
                total[False] += 1
                s = min((1, 2), key=worth)
                if s in trig[f] or worth(s) > n["loud"]: dropped[n["drum"]] += 1; continue
                k = n["a"], n["ty"]; busy[s] = n
                p, o, room, r0 = stored[k + (None,)]; q = min(1000, round(n["src"] / r0 * 256))
                ln = min(room, int(n["sec"] * RATE * q / 256) + 100)
                blocks = (int(ln / (q / 256) / 16) + 8) // 8 * 8                # fewer different entries
                blocks = max(1, min(blocks, int(room / (q / 256) / 16)))
                trig[f][s] = note_id((p, o, blocks, q & 255, q >> 8))
        plan.append((name, start, end, frames, trig))
    # pairs that are rare don't get a mix of their own: the louder drum plays alone
    pairs = Counter(t[0][1] for *_, trig in plan for t in trig.values() if 0 in t)
    for name, start, end, frames, trig in plan:
        for t in trig.values():
            if 0 in t and len(t[0][1]) > 1 and pairs[t[0][1]] < 14:
                t[0] = drum, (max(t[0][1], key=lambda k: peak[k[:2]]),); dropped[True] += 1
        for s in range(3):                      # until when does each one sound?
            fs = [f for f in sorted(trig) if s in trig[f]]
            for f, g in zip(fs, fs[1:] + [end + 60]):
                if isinstance(trig[f][s], tuple):
                    fn, k = trig[f][s]; k = k if fn is drum else (k, 1)
                    held[k] = max(held[k], g - f)
    for name, start, end, frames, trig in plan:
        for t in trig.values():
            for s, v in t.items():
                if isinstance(v, tuple):
                    p, o, ln = v[0](v[1]); t[s] = note_id((p, o, (ln + 15) // 16, 0, 1))
        # ---- pack: equal frames are stored once
        seen, body, seq, loop_at = {}, bytearray(), [], 0
        for f, w in enumerate(frames):
            if f == start: loop_at = len(seq)
            t = trig.get(f) or {}
            if not w and not t:
                if seq and seq[-1] & 0x8000 and seq[-1] < 0xFFFF and loop_at != len(seq): seq[-1] += 1
                else: seq.append(0x8001)
                continue
            for p, r, v in w: codes.setdefault((p, r), len(codes))
            b = bytes([len(w), len(t)]) + b"".join(bytes([codes[p, r], v]) for p, r, v in w) + b"".join(struct.pack(">H", s << 14 | i) for s, i in sorted(t.items()))
            if b not in seen: seen[b] = len(body) // 2; body += b
            seq.append(seen[b])
        assert len(body) < 65536
        while len(blob) % 4: blob.append(0)
        off = len(blob)
        blob += struct.pack(">HHL", len(seq), loop_at if start is not None else 0xFFFF, 8 + len(seq) * 2) + struct.pack(f">{len(seq)}H", *seq) + body
        meta.append(dict(name=name, offset=off, frames=end, loop=start, size=len(blob) - off, most=max(map(len, frames))))
        print(f"{name:8s} {end / FPS:5.1f} s, repeats from {'-' if start is None else round(start / FPS, 1)}, {len(blob) - off:6d} bytes, up to {meta[-1]['most']} writes a frame")
    assert len(table) < 16384 and len(codes) < 256, (len(table), len(codes))
    data = bank.data()
    size = Counter()
    for k, v in stored.items(): size["beside" if k[-1] == 1 else "drums" if isinstance(k[0], tuple) else "instruments"] += v[2] / 1024
    print("  KB:", {k: round(v) for k, v in size.items()}, f"in {len(stored)} pieces, effects {sum(t[2] for t in table[:n_sfx]) // 64} KB")
    (BUILD / "pcm_bank.bin").write_bytes(data)
    (BUILD / "bgm_bank.bin").write_bytes(blob)
    (BUILD / "z80_pcm.bin").write_bytes(z80driver.build())
    # 8 bytes: page, 0, pointer (low byte first, as the Z80 wants it), blocks (the same), step fraction, step
    (BUILD / "snd_table.bin").write_bytes(b"".join(struct.pack("<BBHHBB", p, 0, 0x8000 | o, n, fr, st) for p, o, n, fr, st in table))
    (BUILD / "audio_meta.json").write_text(json.dumps(dict(sfx=[dict(name=ARCADE_SAMPLES[i][1], blocks=table[i][2]) for i in range(n_sfx)], bgm=meta,
                                                           codes=[list(k) for k in codes], silent=silent), indent=1))
    print(f"Samples {len(data) // 1024} KB, songs {len(blob) // 1024} KB, {len(table)} notes; left out: "
          f"{dropped[True]} of {total[True]} drum hits, {dropped[False]} of {total[False]} instrument notes")


if __name__ == "__main__":
    main()
