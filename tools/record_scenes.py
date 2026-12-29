"""Runs the arcade's own program (arcade68k.c) and writes down, picture by picture, what its video chips and its sound chip were told
in the story scenes: before the title (a), before stage 1 (b), after every boss (c1-c7). convert_scenes.py makes the Genesis scenes
from it.   record_scenes.py      Needs a C compiler; about a minute with eight processors. Writes build/scenes/*.npz"""
import ctypes as C
import sys
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import arcade
from arcade import FOES, LIB, P, ROOT, Arcade

OUT = ROOT / 'build' / 'scenes'
# port 3 is the first player's stick and buttons, active low
LEFT, RIGHT, UP, DOWN, PUNCH, JUMP, POWER = (1 << i for i in range(7))


def boot():
    a = Arcade.__new__(Arcade)
    l = a.l = C.CDLL(str(LIB))
    l.arc_mem.restype = l.arc_inputs.restype = C.POINTER(C.c_uint8); l.arc_info.restype = C.c_uint32
    a.rom = arcade.program(); l.arc_init(a.rom)
    a.m = (C.c_uint8 * 0x200000).from_address(C.addressof(l.arc_mem().contents)); a.pad = l.arc_inputs(); a.n = 0
    l.arc_run(200); l.arc_setpc(0x964)
    return a


def state(a): return tuple(a.get(0x113548 + i) for i in range(4)) + (a.get(0x113560),)


def start(a): a.frame(200); a.press(5, 0); a.frame(60); a.press(3, 4)


class Tape:
    def __init__(self, name): self.name, self.rows, self.snd, self.q = name, [], [], (C.c_uint16 * 256)()

    def commands(self, a): return [int(self.q[i]) for i in range(a.l.arc_sound(self.q))]

    def add(self, a, commands):
        """sprites, colours, video registers, tile maps (low bytes), state, camera, first player"""
        m = a.m; f = len(self.rows)
        self.snd += [(f, c) for c in commands]
        self.rows.append(bytes(m[0x100000:0x101000]) + bytes(m[0x104000:0x105000]) + bytes(m[0x108000:0x108080]) + bytes(m[0x18c001:0x198001:2])
                         + bytes(state(a)) + bytes(m[0x113800:0x113808]) + bytes(m[0x111000:0x111080]))

    def save(self):
        v = np.frombuffer(b''.join(self.rows), np.uint8).reshape(len(self.rows), -1)
        np.savez_compressed(OUT / f'{self.name}.npz', v=v, snd=np.array(self.snd, int).reshape(-1, 2))
        return f'{self.name}: {len(self.rows)} pictures'


def intro():
    a = boot(); t = Tape('a')
    for _ in range(2189):
        a.frame(); t.add(a, t.commands(a))
        if state(a)[:2] == (1, 2): break
    return t.save()


def opening():
    a = boot(); t = Tape('b'); start(a)
    for f in range(9000):
        a.pad[3] = 0xff & ~PUNCH if state(a)[:2] == (2, 0) and (f // 8) % 4 == 0 else 0xff
        a.frame(); c = t.commands(a)
        if state(a)[:2] == (2, 1): t.add(a, c)
        elif t.rows: break
    return t.save()


def signed(v): return v - (1 << 32) if v >> 31 else v


def play(a, stage):
    """Plays the stage until its boss is beaten: a tireless hero, and foes who fall at the first blow."""
    stuck, cam = 0, None
    for f in range(110000):
        a.put(P + 46, 10); a.put(P + 47, 3)
        c = a.get(0x113800, 4) >> 8
        stuck = 0 if c != cam else stuck + 1; cam = c
        foes = [FOES + i * 128 for i in range(20) if a.get(FOES + i * 128) and 18 <= a.get(FOES + i * 128 + 1) <= 46]
        for e in foes:
            if a.get(e + 46) > 1: a.put(e + 46, 1)
            a.put(e + 47, 1)
        near = min(((abs(a.get(e + 20, 2) - a.get(P + 20, 2)) + 2 * abs(a.get(e + 32, 2) - a.get(P + 32, 2)), e) for e in foes), default=None)
        pad = 0
        if near:
            dx, dy = (signed((a.get(near[1] + o, 4) - a.get(P + o, 4)) & 0xffffffff) / 256 for o in (24, 28))
            if abs(dy) > 5: pad |= DOWN if dy > 0 else UP
            if abs(dx) > 44: pad |= RIGHT if dx > 0 else LEFT
            elif abs(dy) <= 8:
                if f % 8 < 4: pad |= PUNCH
                if f % 40 < 4: pad |= RIGHT if dx > 0 else LEFT
        else:
            pad |= RIGHT
            if stuck > 120 and stage != 3: pad |= DOWN if (stuck // 90) % 2 else UP
            if stuck > 400 and f % 60 < 6 and stage != 3: pad |= JUMP
        if stuck > 700 and stuck % 500 == 1:            # somebody out of reach: bring him here
            for e in foes:
                if a.get(e + 1) < 36:
                    if stuck > 1100 and stage != 3: a.put(e + 24, a.get(P + 24, 4) + (30 << 8), 4); a.put(e + 28, a.get(P + 28, 4), 4)
                    if stuck > (8000 if stage == 7 else 2600) and (stage != 3 or cam > 2290): a.put(e, 0)
                    continue
                a.put(e + 2, 0x0100, 2); a.put(e + 6, 0); a.put(e + 64, 1); a.put(e + 54, 0, 4); a.put(e + 60, 0, 2)
                a.put(e + 32, a.get(e + 58, 2) << 8 | a.get(e + 35), 4)
                a.put(e + 24, a.get(P + 24, 4) + (30 << 8), 4); a.put(e + 28, a.get(P + 28, 4), 4)
        if stuck > 900 and f % 200 < 6: pad |= POWER
        if state(a)[1] == 6:                            # the countdown: another coin
            a.pad[5] = 0xfe if f % 60 < 6 else 0xff
            pad = PUNCH if 20 <= f % 60 < 26 else 0
        a.pad[3] = 0xff & ~pad
        yield f
        if state(a)[1] not in (4, 6): return
    raise SystemExit(f'stage {stage + 1} was not finished')


def ending(stage):
    a = boot(); t = Tape(f'c{stage}'); start(a); f = 0
    while state(a)[:2] != (2, 4):
        a.pad[3] = 0xff & ~PUNCH if (f // 8) % 4 == 0 else 0xff
        if state(a)[:3] == (2, 2, 0): a.put(0x113560, stage)
        a.frame(); f += 1
        if f > 4000: raise SystemExit('the game does not start')
    a.pad[3] = 0xff
    for _ in play(a, stage): a.frame(); t.commands(a)
    a.pad[3] = 0xff
    for f in range(8000 if stage == 7 else 2600):
        a.frame(); s = state(a); t.add(a, t.commands(a))
        if s[:2] == (2, 4) and f > 4: break
    return t.save()


def job(name): return intro() if name == 'a' else opening() if name == 'b' else ending(int(name[1:]))


if __name__ == '__main__':
    names = sys.argv[1:] or ['c7', 'c6', 'c5', 'c4', 'c3', 'c2', 'c1', 'b', 'a']
    OUT.mkdir(parents=True, exist_ok=True); arcade.build()
    with ProcessPoolExecutor(9) as ex:
        for r in ex.map(job, names): print(' ', r, flush=True)
