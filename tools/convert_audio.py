"""Convert the arcade's sound: effects and voices, and its own music.

The music is not written down here: tools/soundlog.c runs the arcade board's sound program (Z80) and records what it sends
to its two sound chips. The YM2151 part (five voices) becomes YM2612 register writes; the sample part is shared out over
the three music streams of the Genesis driver (see z80driver.py): one for drums, two for instruments that need any pitch."""
import json
import math
import os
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

# Effects: name, code in the arcade's sound program, seconds, seconds skipped at the start.
# Which move plays which code was read from the arcade's program: events (table at 0x3816: event -> code), swings per hero and move
# (0x275E8), blows that land (0x2C7E2), blows a hero takes (0x271A2), the six powers (0xC08A).
EFFECTS = [
    ("HIT", 0x50, 0.31, 0), ("HIT_B", 0x51, 0.33, 0), ("HIT_C", 0x53, 0.34, 0), ("HIT_D", 0x54, 0.32, 0),   # blows that land
    ("SWING", 0x56, 0.28, 0), ("SWING_WIDE", 0x55, 0.42, 0),
    ("FALL", 0x57, 0.48, 0),                                    # a body meets the floor
    ("EXPLODE", 0x5D, 0.95, 0),
    ("CYCLOPS", 0x58, 0.75, 0), ("COLOSSUS", 0x19, 1.1, 0), ("WOLVERINE", 0x30, 1.15, 0.2),                 # the mutant powers
    ("STORM", 0x37, 1.3, 0.55), ("NIGHTCRAWLER", 0x2A, 0.95, 0), ("DAZZLER", 0x45, 1.4, 0.55),
    ("LASER", 0x0E, 0.7, 0), ("HOVER", 0x1D, 0.5, 0), ("FIRE", 0x08, 1.0, 0), ("ROCK", 0x23, 0.8, 0), ("BOLT", 0x47, 0.75, 0),
    ("ORB", 0x4C, 0.85, 0), ("HEAL", 0x4B, 0.75, 0), ("SELECT", 0xC5, 0.25, 0),
    ("HURT_M", 0x6E, 0.30, 0), ("HURT_F", 0xBC, 0.42, 0), ("DIE_M", 0x73, 1.1, 0), ("DIE_F", 0xBF, 1.3, 0),
    ("SHOUT_M", 0xBD, 0.45, 0), ("SHOUT_F", 0xBE, 0.42, 0), ("BOSS_HURT", 0xB7, 0.55, 0),
]
# Voices: address (several are said one after the other), rate and seconds, words checked with speech recognition
VOICES = [
    ("VOX_WELCOME", (0x15E40A, 0x160FBC), 19999, 1.30),     # "Welcome! To die!" (Magneto)
    ("VOX_LAUGH",   0x14EC19, 19999, 2.05),                 # evil laughter, for the other bosses
    ("VOX_XMEN",    0x1844B9, 19500, 1.15),                 # "X-Men!"
    ("VOX_KO",      0x0BC4C1, 15000, 1.15),                 # a boss goes down
    ("VOX_NICE",    0x108332, 20062, 0.75),                 # "Nice job!"
    ("VOX_CALL",    0x0CE584, 19999, 1.10),                 # "X-Men!" (Professor X)
    ("VOX_CYCLOPS", 0x0C0000, 19999, 0.65),                 # the heroes' names, in the order of HERO_*
    ("VOX_COLOSSUS", 0x0C192D, 19999, 0.70),
    ("VOX_WOLVERINE", 0x0C3445, 19999, 0.86),
    ("VOX_STORM",   0x0C5556, 19999, 0.64),
    ("VOX_NIGHTCRAWLER", 0x0C6DF8, 19999, 0.81),
    ("VOX_DAZZLER", 0x0C8D36, 19999, 0.70),
]
# event of the arcade -> effect here, for swings and blows
EVENT_SFX = {0x44: "SWING_WIDE", 0x45: "SWING_WIDE", 0x4C: "SWING_WIDE", 0: "HIT", 1: "HIT_B", 2: "HIT", 3: "HIT_C", 4: "HIT_D", 0x3B: "HIT_C", 9: "SWING_WIDE", 10: "SWING"}
HERO_MOVES = [0, 1, 2, 3, 6, 7, 5, 10, 3, 12]      # the arcade's numbers of the blows, from BLOW0 to THROW as in HERO_ANIMS, then FLY

# name, number of the song in the arcade's sound program, frames until it repeats (0 = plays once)
SONGS = [
    ("TITLE", 0xE7, 0), ("INTRO", 0xE2, 3197), ("SELECT", 0xDB, 2356),
    ("STAGE1", 0xD0, 3417), ("STAGE2", 0xD1, 3700), ("STAGE3", 0xD2, 3418), ("STAGE4", 0xD3, 3416),
    ("STAGE5", 0xD4, 3101), ("STAGE6", 0xD5, 4069), ("STAGE7", 0xD6, 2640), ("STAGE8", 0xD7, 1885),
    ("BOSS", 0xD8, 2065), ("CLEAR", 0xDA, 0), ("ENDING", 0xE5, 3735),
    # under the story scenes: played as long as the scene lasts
    ("TITLE2", 0xE8, 0), ("CALL", 0xDC, 0, 700), ("ISLAND", 0xDD, 0), ("KITTY", 0xDE, 0, 400), ("CALL2", 0xE0, 0, 560), ("SPACE", 0xE1, 0, 500),
]
# What is only heard in the story scenes: its number in the sound program, seconds,
# which bank: 0 = up to stage 3, 1 = after that. Kept apart (scene_pcm0/1.bin), see md/scene.c
SCENE_SOUNDS = [
    (0x3B, 2.6, 0, 1), (0x34, 2.6, 0), (0x7A, 0.95, 0), (0xBB, 0.75, 0), (0x40, 1.5, 0), (0x5B, 2.5, 0, 1), (0x36, 2.6, 0), (0xAD, 0.5, 1), (0x24, 2.2, 1), (0x4F, 1.8, 1),
    (0x17, 1.8, 1), (0xA8, 0.35, 1), (0x41, 0.9, 1), (0xC7, 2.5, 1),
    # spoken: Magneto, Professor X, Kitty Pryde, Mystique
    (0x9F, 1.6, 0), (0xA0, 3.55, 0), (0xA1, 3.35, 0), (0xA2, 1.3, 0), (0x7E, 1.6, 0), (0x80, 1.85, 0), (0x81, 3.0, 0), (0x82, 0.85, 0), (0x83, 2.15, 0), (0x8C, 1.9, 1),
    (0x84, 2.4, 1), (0x8E, 2.65, 1), (0x85, 3.35, 1), (0x86, 2.9, 1), (0x87, 1.5, 1), (0x88, 3.0, 1), (0x89, 1.85, 1),
]
SCENE_KNOWN = {0xA3: "VOX_XMEN", 0x7F: "VOX_CALL", 0xBA: "VOX_NICE", 0xAC: "VOX_LAUGH"}       # heard in the game too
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


def resample(x, src_rate, dst_rate, taps=24):
    if dst_rate < src_rate:         # take away what the lower rate can't hold
        fc = 0.46 * dst_rate / src_rate
        k = np.arange(-taps, taps + 1)
        h = 2 * fc * np.sinc(2 * fc * k) * np.hamming(2 * taps + 1)
        x = np.convolve(np.pad(x, taps), h / h.sum(), "valid")
    n = max(16, int(len(x) * dst_rate / src_rate))
    return np.interp(np.arange(n) * src_rate / dst_rate, np.arange(len(x)), x)


def upper(x):
    """How much of a sound lies in the upper half of its band."""
    sp = np.abs(np.fft.rfft(x)) ** 2
    return float(sp[int(len(sp) * 0.46):].sum() / sp.sum())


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
    raise SystemExit("A C compiler for this computer was not found (gcc or clang on the PATH). It is needed besides the Genesis compiler:\n"
                     "it builds the small programs that run the arcade's own code. On Windows for example w64devkit or MinGW-w64, 64-bit.")


def compile_host(*args):
    """Compiles something for this computer. The compiler's own folder goes on the PATH: on Windows it needs its libraries from there."""
    gcc = host_gcc()
    r = subprocess.run([gcc, "-O2", "-w", *map(str, args)], capture_output=True, text=True, errors="replace",
                       env=dict(os.environ, PATH=str(Path(gcc).parent) + os.pathsep + os.environ["PATH"]))
    if r.returncode: raise SystemExit(f"{gcc} failed ({r.returncode}):\n{r.stdout}{r.stderr}")


def record(rom):
    LOGS.mkdir(parents=True, exist_ok=True)
    exe = LOGS / "soundlog.exe"
    compile_host("-o", exe, ROOT / "tools/soundlog.c")
    compile_host("-o", LOGS / "ym2151.exe", ROOT / "tools/ym2151.c", "-lm")
    (LOGS / "z80.bin").write_bytes(rom.z80); (LOGS / "pcm.bin").write_bytes(rom.pcm)
    run = [subprocess.Popen([str(exe), str(LOGS / "z80.bin"), str(LOGS / "pcm.bin"),
                             str(int((2 * loop / FPS if loop else 20) + 40)), str(code), "0", str(LOGS / name)]) for name, code, loop, *_ in SONGS]
    assert all(p.wait() == 0 for p in run)


def record_effect(args):
    """One effect as the arcade plays it: FM voices and samples together, at 62500 Hz."""
    pcm, (name, code, sec, skip) = args
    fn = LOGS / f"fx_{code:02x}"; raw = LOGS / f"fx_{code:02x}.raw"
    subprocess.run([str(LOGS / "soundlog.exe"), str(LOGS / "z80.bin"), str(LOGS / "pcm.bin"), "6", str(code), "0", str(fn)], check=True)
    subprocess.run([str(LOGS / "ym2151.exe"), str(fn), "1", "4", str(raw)], check=True)
    x = np.fromfile(raw, np.int16) * 4 * 0.2                    # the board mixes the FM chip in at a fifth
    vol = 64
    for f, evs in load(fn.name)[0].items():
        for e in evs:
            if e[0] != 1: continue
            _, _, _, ad, pitch, v, _, ty, _, _ = e
            y = decode(pcm, ad, ty & 12, raw_len(pcm, ad, ty & 12)) * 256
            y = resample(y, pitch / 65536 * 48000, 62500) * 10 ** (-36 * v / 64 / 20) / 4 * 0.7
            o = int(f / FPS * 62500); y = y[:len(x) - o]; x[o:o + len(y)] += y; vol = min(vol, v)
    x = x[int(skip * 62500):int((skip + sec) * 62500)]
    on = np.nonzero(np.abs(x) > np.abs(x).max() * 0.03)[0]
    return x[on[0]:], vol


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
    name, _, loop, *cut = args
    ev, last = load(name)
    start, end = None, min([last + 2] + cut)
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
    with ProcessPoolExecutor(7) as ex:
        songs = list(ex.map(convert_song, SONGS))
        effects = list(ex.map(record_effect, [(pcm, e) for e in EFFECTS]))
        scene = list(ex.map(record_effect, [(pcm, (hex(c), c, sec, 0)) for c, sec, *_ in SCENE_SOUNDS]))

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
    halves = []
    for (name, code, *_), (w, vol) in zip(EFFECTS, effects):
        full, low = resample(w, 62500, RATE, 140), resample(w, 62500, RATE / 2, 280)
        above = upper(full)
        half = bool(above < 0.07)               # nothing much up there: half the rate is enough
        x = fade(low if half else full, 200 if len(full) > 3000 else 100)
        x = np.tanh(x / np.abs(x).max() * 2.0) / np.tanh(2.0) * lin(max(0, vol - 8) if vol < 64 else 0)
        p, o, n = store(np.round(x * PEAK_SFX))
        halves += [name] * half
        table.append((p, o, (n * (2 if half else 1) + 15) // 16, 0, 0 if half else 1))
    for name, addr, rate, sec in VOICES:
        x = np.concatenate([decode(pcm, a, 8, min(int(sec * rate), raw_len(pcm, a, 8))) for a in (addr if isinstance(addr, tuple) else (addr,))])
        half = name == "VOX_LAUGH"              # the words need their s and t
        halves += [name] * half
        x = fade(resample(x, rate, RATE / 2, 48) if half else resample(x, rate, RATE), 200)
        x = np.tanh(x / np.abs(x).max() * 2.2) / np.tanh(2.2)
        p, o, n = store(np.round(x * PEAK_SFX))
        table.append((p, o, (n * (2 if half else 1) + 15) // 16, 0, 0 if half else 1))
    names = [e[0] for e in EFFECTS] + [v[0] for v in VOICES]
    print("Effects at half the rate:", ", ".join(halves))
    # which swing and which blow belongs to each hero's moves
    m68 = rom.rom68k
    moves = {k: [[names.index(EVENT_SFX[m68[at + h * 16 + (4 if h == 0 and mv == 5 else mv)]]) for mv in HERO_MOVES] for h in range(6)] for k, at in (("swing", 0x275E8), ("hit", 0x2C7E2))}

    # the scenes' own: longer ones are cut where it is quiet, because no sample may cross a 32 KB line
    apart, codes_at = [Bank(), Bank()], [{k: [(0, names.index(v))] for k, v in SCENE_KNOWN.items()} for _ in range(2)]
    for (code, sec, *banks), (w, _) in zip(SCENE_SOUNDS, scene):
        full, low = resample(w, 62500, RATE, 140), resample(w, 62500, RATE / 2, 280)
        half = bool(code < 0x7E and upper(full) < 0.12); x = fade(low if half else full, 200); rate = RATE / 2 if half else RATE
        x = np.tanh(x / np.abs(x).max() * 2.2) / np.tanh(2.2); parts, at = [], 0
        while len(x) - at > 32000:
            lo, hi = at + 16000, at + 32000; e = np.convolve(np.abs(x[lo:hi]), np.ones(400) / 400, "same")
            step = rate / FPS; cut = int(round((lo + int(np.argmin(e))) / step) * step); parts.append((at, cut)); at = cut
        for bk in banks:
            codes_at[bk][code] = []
            for a, b in parts + [(at, len(x))]:
                y = x[a:b].copy(); y[-60:] *= np.linspace(1, 0, min(60, len(y)))
                pg, o = apart[bk].add(np.round(y * PEAK_SFX).astype(np.int8).tobytes() + bytes(48))
                codes_at[bk][code].append((round(a / rate * FPS), len(table))); names.append(f"SCENE_{code:02X}")
                table.append((0x80 | pg, o, (len(y) * (2 if half else 1) + 15) // 16, 0, 0 if half else 1))
    for i, bk in enumerate(apart): (BUILD / f"scene_pcm{i}.bin").write_bytes(bk.data())
    print("Only in scenes:", [len(bk.data()) // 1024 for bk in apart], "KB")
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
        if not dr and upper(resample(wave[k], r0, RATE)) < 0.004: r0 *= 2       # a deep instrument: half the rate is enough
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
            if 0 in t and len(t[0][1]) > 1 and pairs[t[0][1]] < 17:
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
    print("  KB:", {k: round(v) for k, v in size.items()}, f"in {len(stored)} pieces, effects {sum(t[2] / (1 if t[4] else 2) for t in table[:n_sfx] if t[0] < 128) // 64:.0f} KB")
    (BUILD / "pcm_bank.bin").write_bytes(data)
    (BUILD / "bgm_bank.bin").write_bytes(blob)
    (BUILD / "z80_pcm.bin").write_bytes(z80driver.build())
    # 8 bytes: page, 0, pointer (low byte first, as the Z80 wants it), blocks (the same), step fraction, step
    (BUILD / "snd_table.bin").write_bytes(b"".join(struct.pack("<BBHHBB", p, 0, 0x8000 | o, n, fr, st) for p, o, n, fr, st in table))
    (BUILD / "audio_meta.json").write_text(json.dumps(dict(sfx=[dict(name=names[i], blocks=table[i][2]) for i in range(n_sfx)], moves=moves, bgm=meta,
                                                           scene=[{str(k): v for k, v in c.items()} for c in codes_at], songs={str(x[1]): i for i, x in enumerate(SONGS)},
                                                           codes=[list(k) for k in codes], silent=silent), indent=1))
    print(f"Samples {len(data) // 1024} KB, songs {len(blob) // 1024} KB, {len(table)} notes; left out: "
          f"{dropped[True]} of {total[True]} drum hits, {dropped[False]} of {total[False]} instrument notes")


if __name__ == "__main__":
    main()
