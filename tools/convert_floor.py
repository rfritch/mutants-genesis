"""Where one can stand, from the arcade's own floor maps -> build/floor.bin

Each stage has a map (0x2BCBC): for every 8 pixels to the right the number of a column, and for every column 32 heights, one per
8 lanes going away from the viewer. 0 is the floor, 254 a wall, 255 a hole, 8 to 64 a rock. Here a column becomes two bytes: the
first and the last lane one can stand on; first > last = nowhere. Rocks count as walls (the arcade lets one jump onto the low ones)."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmen_rom import XMenROM
from convert_waves import WIDTH

BUILD = Path(__file__).resolve().parent.parent / "build"
MAPS = 0x2BCBC
LEFT = [32, 160, 32, 32, 32, 32, 32, 0]     # where our stages begin in the arcade's (convert_stages.py)
LANES = 136, 216                            # LANE_Y_MIN, LANE_Y_MAX in engine.h
LINE0 = [366, 366, 374, 366, 366, 366, 366, 366]    # the arcade's lane 0 is on this line of our picture
# The second part of stage 5 has coordinates of its own in the arcade: there the edge of the pit is set by hand (from, to, last lane)
STAGE5_PART2, PIT = 1344, (1460, 1670, 204)
# The stairs across stage 2 close it from front to back: in the arcade the way ends there. Here one passes in front of them
STAGE2_PASS = 206


def convert(d):
    out, at = bytearray(), []
    for s in range(8):
        cols, heights = struct.unpack_from(">2I", d, MAPS + 8 * s)
        at.append(len(out))
        for x in range(0, WIDTH[s], 8):
            free = [True] * (LANES[1] - LANES[0] + 1)
            if s == 4 and x >= STAGE5_PART2:
                if PIT[0] <= x < PIT[1]:
                    free = [LANES[0] + i <= PIT[2] for i in range(len(free))]
            else:
                a = struct.unpack_from(">I", d, heights + 4 * d[cols + (x + LEFT[s]) // 8])[0]
                free = [d[a + (LINE0[s] - LANES[0] - i) // 8] == 0 for i in range(len(free))]
                if s == 1 and x > 1000:
                    free = [f or LANES[0] + i >= STAGE2_PASS for i, f in enumerate(free)]
            runs, i = [], 0                 # the widest stretch
            while i < len(free):
                k = i
                while k < len(free) and free[k]:
                    k += 1
                if k > i:
                    runs.append((k - i, i + LANES[0], k - 1 + LANES[0]))
                i = k + 1
            out += bytes(max(runs, default=(0, 255, 0))[1:])
    return bytes(out), at


if __name__ == "__main__":
    data, at = convert(XMenROM().rom68k)
    (BUILD / "floor.bin").write_bytes(struct.pack(">8H", *at) + data)
    print(f"Floor maps {len(data)} bytes")
