"""Read who appears where from the arcade's own lists -> build/waves.json

Each stage has a list at (0x2DADE)[stage]. An entry, 16 bytes: camera x that sets it off, rank, how readily he shoots (of 256), x, y, z, a record,
flags. A record starts with the kind of character, its colour, ..., and has its strength at +8: for a soldier the number of
times he must be knocked down, for a boss the length of the bar. Rank: bit 7 = boss or scenery; bit 4 = only at exactly this
rank; else from this rank up. The rank grows with the number of players: 3 for one, 4 for two at the normal setting.
A Sentinel whose record ends in one of the two CARRY routines drops something, but the arcade only sends those when two or
more play: with one player there is nothing to pick up in the whole game."""
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM

BUILD = Path(__file__).resolve().parent.parent / "build"
LISTS = 0x2DADE
CARRY = {0x1BB4A: 1, 0x1BB64: 2}        # health, mutant power
RANK = (3, 4)                           # one player, two players

# character in the arcade -> character here (numbers of ENEMY_DEFS in convert_sprites.py). Who isn't here has no pictures in
# this port: gun turrets, wasps, plants, slime, bats, fish and the two bosses halfway through stages 3 and 4.
SAME = {18: 0, 19: 1, 20: 1, 21: 2, 25: 3, 26: 3, 36: 4, 37: 5, 38: 6, 39: 7, 44: 8, 41: 9, 43: 10, 45: 11, 46: 11, 35: 1}
STAGE_SOLDIERS = [(0, 1), (0, 1), (0, 2), (0, 2), (0, 1), (0, 1), (0, 3), ()]
WIDTH = [2272, 3136, 3264, 2560, 3040, 2624, 3840, 544]     # of the stages here (convert_stages.py)
# lane: y grows away from the viewer
FRONT, BACK = 208, 144


def entries(d, stage):
    a, end = struct.unpack_from(">2I", d, LISTS + stage * 4)
    if stage == 7:
        end = a + 0x200
    while a < end:
        rec = struct.unpack_from(">I", d, a + 10)[0]
        x = struct.unpack_from(">H", d, a)[0]
        if 0x2DA00 <= rec < 0x2E3E0 and x < 0x2000:
            yield x, d[a + 2], d[a + 3], struct.unpack_from(">3H", d, a + 4), rec
            a += 16
        else:
            a += 2


def convert(rom):
    d, out = rom.rom68k, []
    for s in range(8):
        found = []
        for x, rank, aim, (ex, ey, _), rec in entries(d, s):
            if rank == 0xFF:
                rec += 4
            kind = d[rec]
            if kind not in SAME or (rank >= 0x80 and rank != 0xFF):
                continue
            here = SAME[kind]
            who = 3 if rank == 0xFF else sum((1 << i) for i, r in enumerate(RANK) if (rank & 15 == r if rank & 16 else rank <= r))
            item = CARRY.get(struct.unpack_from(">I", d, rec + 16)[0], 0) if here == 0 else 0
            if item:
                who &= 2
            if not who:
                continue
            if here < 4 and here not in STAGE_SOLDIERS[s]:
                here = 0        # as strong as the one he stands in for
            y = max(BACK, min(FRONT, FRONT - (ey - 0x80) * (FRONT - BACK) // 0x60))
            found.append([x, here, 1 if ex < x + 160 else 0, who, item, d[rec + 8], y, aim])
            if here >= 4 and s == 1:
                break           # what follows is the other way through the factory
        if s == 2:              # its boss waits in a room of his own, which has its own coordinates
            boss = [e for e in found if e[1] >= 4]
            found = [e for e in found if e[1] < 4] + boss[-1:]
            found[-1][0] = found[-2][0] + 0x100
        found.sort(key=lambda e: e[0])
        # the same distances, fitted to the length of the stage here
        x0, x1, last = found[0][0], found[-1][0], WIDTH[s] - 320
        rows, cam = [], -999
        for e in found:
            c = 40 + (e[0] - x0) * (last - 40) // max(1, x1 - x0) if s != 7 else 96
            if rows and rows[-1][1] >= 4:
                cam = max(c, cam + 8)       # a boss fights alone: the others wait for the end of that
            elif c - cam >= 40 or e[1] >= 4:
                cam = max(c, cam)           # those who come almost together, come together
            rows.append([cam] + e[1:])
        out.append(rows)
        n = [sum(1 for r in rows if r[1] < 4 and r[3] >> p & 1) for p in (0, 1)]
        print(f"Stage {s+1}: {n[0]} soldiers for one player, {n[1]} for two, {sum(1 for r in rows if r[4])} of them carry something, "
              f"{len(set(r[0] for r in rows))} fights, bosses {[(r[1], r[5]) for r in rows if r[1] >= 4]}")
    return out


if __name__ == "__main__":
    w = convert(XMenROM())
    (BUILD / "waves.json").write_text(json.dumps(w))
