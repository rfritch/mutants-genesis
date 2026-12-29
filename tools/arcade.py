"""The same duel on the arcade and here: one enemy against a hero who only stands there, for a minute. Prints when he was first
hit, how often he went down, light blows, damage, pictures from fall to fall, distance, and how long the enemy struck and walked.
arcade.py [kinds 0-11, all without]      The arcade's program runs in arcade68k.c; needs a C compiler and PICODRIVE."""
import ctypes as C
import json
import os
import struct
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM
ROOT = Path(__file__).resolve().parent.parent
LIB = ROOT / 'build' / ('arcade68k' + ('.dll' if os.name == 'nt' else '.so'))
N = 3600
# our number, a stage where he is, how readily he shoots; and the arcade's number
KINDS = [('Sentinel', 0, 0, 18), ('Heavy', 0, 40, 19), ('Alligator', 2, 0, 21), ('Hover', 6, 0, 25), ('Pyro', 0, 255, 36), ('Blob', 1, 56, 37),
         ('Wendigo', 2, 96, 38), ('Nimrod', 3, 64, 39), ('White Queen', 4, 128, 44), ('Juggernaut', 4, 200, 41), ('Monolith', 5, 144, 43), ('Magneto', 7, 96, 46)]
P, FOES = 0x111000, 0x111300        # first player, first enemy: 128 bytes each. +1 kind, +2 state, +24 x, +46 bar, +47 guard, +112 aim
LIST, LIST_END = 0x2e3e6, 0x2ed48   # who comes in stage 1


class Arcade:
    def __init__(self):
        l = self.l = C.CDLL(str(LIB))
        l.arc_mem.restype = l.arc_inputs.restype = C.POINTER(C.c_uint8); l.arc_info.restype = C.c_uint32
        self.rom = program()
        l.arc_init(self.rom)
        self.m = (C.c_uint8 * 0x200000).from_address(C.addressof(l.arc_mem().contents)); self.pad = l.arc_inputs(); self.n = 0
        l.arc_run(200); l.arc_setpc(0x964); self.frame(200)         # past the test of the chips
        self.press(5, 0); self.frame(60)                            # a coin

    def get(self, a, n=1): return int.from_bytes(bytes(self.m[a:a + n]), 'big')

    def put(self, a, v, n=1):
        for i, x in enumerate(v.to_bytes(n, 'big')): self.m[a + i] = x

    def press(self, port, bit): self.pad[port] = 0xff & ~(1 << bit); self.frame(6); self.pad[port] = 0xff

    def frame(self, n=1):
        for _ in range(n):
            self.l.arc_run(12000)
            if self.m[0x18fa01] & 4: self.l.arc_irq(3)
            self.l.arc_run(12000)
            if self.m[0x108001] & 32: self.l.arc_irq(5)
            self.l.arc_run(6000); self.n += 1
            if self.l.arc_info(1): raise SystemExit(f'the arcade program stopped at {self.l.arc_info(2):x}')


def build():
    from convert_audio import host_gcc
    subprocess.run([host_gcc(), '-O2', '-shared', '-fPIC', '-o', str(LIB), str(ROOT / 'tools/arcade68k.c')], check=True)


def program():
    return bytes(XMenROM().rom68k)


def spawn_records(rom):
    """kind -> the first record that describes one of them"""
    lists = [0x2e3e6, 0x2ed48, 0x2fd0c, 0x30b8e, 0x318a0, 0x325f2, 0x32ea4, 0x33626, 0x33800]; out = {}
    a = lists[0]
    while a < lists[-1]:
        p = struct.unpack_from('>I', rom, a + 10)[0]
        if 0x2da00 <= p < 0x2e3e0 and struct.unpack_from('>H', rom, a)[0] < 0x2000:
            q = p + 4 if rom[a + 2] == 255 else p
            out.setdefault(rom[q], q); a += 16
        else: a += 2
    return out


def report(hits, downs, bar, dist, strike, walk):
    first = min(hits + downs, default=0); gap = (downs[-1] - downs[0]) / max(1, len(downs) - 1) if downs else 0
    return (f'first {first:4}, down {len(downs):3}, light {len(hits):3}, damage {bar:3}, every {gap:4.0f}, '
            f'distance {sum(dist) / max(1, len(dist)):4.0f}, strikes {100 * strike // N:2}%, walks {100 * walk // N:2}%')


def arcade(kind, aim):
    a = Arcade(); rec = spawn_records(a.rom)[kind]; e, n = LIST, 0
    while e < LIST_END:                         # the first who comes is ours, nobody else does
        p = a.get(e + 10, 4)
        if 0x2da00 <= p < 0x2e3e0 and a.get(e, 2) < 0x2000:
            q = p + 4 if a.get(e + 2) == 255 else p
            if 18 <= a.get(q) <= 46 and not n and a.get(e + 2) & 15 <= 3: a.put(e + 10, rec, 4); a.put(e + 2, 0); a.put(e, 0, 2); n = 1
            else: a.put(e + 2, 0x17)
            e += 16
        else: e += 2
    a.press(3, 4)
    while a.get(0x113548, 2) != 0x204:          # until stage 1 is on
        a.frame(4); a.pad[3] = 0xef if (a.n // 16) % 2 else 0xff
        if a.n > 9000: raise SystemExit('the arcade did not start')
    a.pad[3] = 0xff; a.frame(5)
    foes = [FOES + i * 128 for i in range(20) if a.get(FOES + i * 128)]
    for e in foes:
        a.put(e + 112, aim)
        if kind in (37, 38, 41, 43):            # their entrances never end here: put them on the ground
            a.put(e + 2, 0x0100, 2); a.put(e + 6, 0); a.put(e + 64, 1); a.put(e + 54, 0, 4); a.put(e + 60, 0, 2)
            a.put(e + 32, a.get(e + 58, 2) << 8 | a.get(e + 35), 4)
    last, hits, downs, bar, dist, st = None, [], [], 0, [], {}
    for k in range(N):
        a.frame(); h = a.get(P + 46), a.get(P + 47)
        if last and h[0] < last[0]: downs.append(k); bar += last[0] - h[0]
        elif last and h[1] < last[1]: hits.append(k)
        if h[0] < 6 and a.get(P + 2) == 1: a.put(P + 46, 10); h = 10, h[1]
        last = h
        for e in foes[:1]:
            d = (a.get(e + 24, 4) - a.get(P + 24, 4)) & 0xffffffff
            dist.append(abs(d - (d >> 31 << 32)) / 256); s = a.get(e + 2); st[s] = st.get(s, 0) + 1
    return report(hits, downs, bar, dist, st.get(7, 0), st.get(2, 0))


def port(stage, kind, aim):
    from look import start
    waves = json.loads((ROOT / 'build/waves.json').read_text()); rows = [r for w in waves for r in w]
    i = next(i for i in range(sum(map(len, waves[:stage])), len(rows)) if rows[i][1] == kind and rows[i][3] & 1)
    e = start(stage, 2); e.run(40)
    for name, v in (('next', i), ('last', i + 1), ('cam_lock_x', rows[i][0]), ('wave_out', 1)): e.set('g', name, v)
    last, hits, downs, bar, dist, st, k, idle = None, [], [], 0, [], {}, 0, 0
    while k < N and idle < 400:
        e.run(1); on = [i for i in range(5) if e.get('e', 'active', i)]
        if not on: idle += 1; continue
        if e.get('e', 'enter', on[0]): e.set('p', 'hp', 10); continue       # the arcade's entrances are skipped too
        k += 1; i = on[0]; e.set('e', 'aim', aim, i); h = e.get('p', 'hp'), e.get('p', 'guard')
        if last and h[0] < last[0]: downs.append(k); bar += last[0] - h[0]
        elif last and h[1] < last[1]: hits.append(k)
        if h[0] < 6 and e.get('p', 'state') == 0: e.set('p', 'hp', 10); h = 10, h[1]
        last = h; dist.append(abs(e.get('e', 'x', i) - e.get('p', 'x'))); s = e.get('e', 'state', i); st[s] = st.get(s, 0) + 1
    return report(hits, downs, bar, dist, sum(st.get(s, 0) for s in (2, 3, 4, 5)), st.get(1, 0))


def job(a): return arcade(*a[1:]) if a[0] else port(*a[1:])


if __name__ == '__main__':
    build()
    which = [int(x) for x in sys.argv[1:]] or range(len(KINDS)); jobs = []
    for k in which: _, stage, aim, theirs = KINDS[k]; jobs += [(1, theirs, aim), (0, stage, k, aim)]
    with ProcessPoolExecutor(8) as ex: res = list(ex.map(job, jobs))
    for n, k in enumerate(which): print(f'{KINDS[k][0]:12} arcade: {res[2 * n]}\n{"":12} here:   {res[2 * n + 1]}')
