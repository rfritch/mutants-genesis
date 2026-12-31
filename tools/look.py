"""Contact sheet: start stages with a hero, let a simple bot fight, save pictures.   look.py out.png [stages 0-7] [hero 0-5]"""
import sys
from pathlib import Path
import numpy as np
from PIL import Image
sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu


def until(e, mode, limit=600, pad=''):
    """Run until the game is in a mode (MODE_* in engine.h)."""
    for _ in range(limit):
        if e.get('g', 'mode') == mode: return True
        e.run(1, pad)
    raise SystemExit(f"mode {mode} not reached, still in {e.get('g', 'mode')}")


def skip(e, limit=400):
    """Past a story scene, if one comes."""
    while e.get('g', 'mode') != 2 and e.get('g', 'mode') != 3: e.run(1)
    while e.get('g', 'mode') == 2: e.run(2, 'START'); e.run(4)


def title(e):
    """From power-on to the title: past the story, but not past the logo's entrance."""
    e.run(40); e.tap('START')
    until(e, 0, 900); e.run(5)


def start(stage, hero, p2=None, **kw):
    e = Emu(**kw); title(e)
    for _ in range(stage): e.tap('RIGHT')
    e.tap('START'); until(e, 1); e.run(20); e.set('g', 'sel_p1', hero); e.run(5)
    if p2 is not None: e.tap('', 'START'); e.set('g', 'sel_p2', p2); e.run(3); e.tap('', 'B')
    e.tap('B'); skip(e); until(e, 3); e.run(3)
    while e.get('g', 'entrance'): e.run(1)
    return e


def bot(e, f, i=0):
    """Pads for a simple player: walk to the nearest living enemy and hit it."""
    px, py = e.get('p', 'x', i), e.get('p', 'y', i); best = None
    for k in range(5):
        if e.get('e', 'active', k) and e.get('e', 'state', k) not in (7, 8):
            dx, dy = e.get('e', 'x', k) - px, e.get('e', 'y', k) - py
            if best is None or abs(dx) + abs(dy) < abs(best[0]) + abs(best[1]): best = dx, dy
    if best is None:            # something in the way: round it
        stuck, was = e.__dict__.setdefault('stuck', {}).get(i, (0, None)); stuck = stuck + 1 if px == was else 0; e.stuck[i] = stuck, px
        return 'RIGHT' if stuck < 30 else 'RIGHT DOWN' if stuck // 45 % 2 else 'RIGHT UP'
    dx, dy = best; out = []
    if abs(dy) > 5: out.append('DOWN' if dy > 0 else 'UP')
    if abs(dx) > 44 or (dx < 0) != bool(e.get('p', 'facing_left', i)): out.append('RIGHT' if dx > 0 else 'LEFT')
    if abs(dx) <= 56 and abs(dy) <= 8 and f % 8 < 3: out.append('B')
    return ' '.join(out)


if __name__ == '__main__':
    out = sys.argv[1]; stages = [int(c) for c in (sys.argv[2] if len(sys.argv) > 2 else '01234567')]; hero = int(sys.argv[3]) if len(sys.argv) > 3 else 2
    rows = []
    for s in stages:
        e = start(s, hero); row = []
        for f in range(1500):
            if f % 300 == 150: row.append(e.pic())
            e.run(1, bot(e, f)); e.set('p', 'hp', 10)
        rows.append(np.hstack(row))
    Image.fromarray(np.vstack(rows)).save(out)
