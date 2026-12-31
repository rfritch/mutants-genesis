"""A bot plays the whole game, title to ending, with the controller only: it reads the game's memory (its eyes) and never writes it.

  playthrough.py [--hero 0-5] [--seed n] [--record video.mp4]     --search n: try n seeds of every hero, best first
The game is deterministic: the same hero and seed always give the same run. Recording needs ffmpeg (or Python's imageio_ffmpeg)."""
import argparse
import random
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu

NAMES = ['Cyclops', 'Colossus', 'Wolverine', 'Storm', 'Nightcrawler', 'Dazzler']
TITLE, SELECT, SCENE, PLAY, CLEAR, OVER = range(6)
P_IDLE, P_WALK, P_JUMP, P_FLY, P_BLOW = range(5)
P_THROW, P_HURT, P_KNOCK, P_GETUP, P_POWER, P_VICTORY, P_WALKUP = range(12, 19)
E_IDLE, E_WALK, E_ATK1, E_ATK2, E_ATK3, E_ATK4, E_HURT, E_DOWN, E_GETUP = range(9)
SHOT, ORB, HEALTH = 1, 3, 4
FPS = 60        # PicoDrive gives 735 sound samples a picture at 44100 Hz


class Bot:
    def __init__(self, e, hero, seed):
        self.e, self.hero, self.r = e, hero, random.Random(seed)
        self.cool = self.jump_dir = 0
        self.last, self.side, self.stuck, self.was = set(), 7, 0, 0

    def tap(self, k):
        """A button only counts when it was up the frame before."""
        return set() if k in self.last else {k}

    def fight(self):
        e, g = self.e, lambda n: self.e.get('p', n)
        x, y, st, hp, cam = g('x'), g('y'), g('state'), g('hp'), e.get('g', 'cam_x')
        left = bool(g('facing_left'))
        if st in (P_THROW, P_HURT, P_KNOCK, P_GETUP, P_POWER, P_VICTORY): return set()
        foes = [(e.get('e', 'x', i), e.get('e', 'y', i), e.get('e', 'state', i), e.get('e', 'is_boss', i))
                for i in range(5) if e.get('e', 'active', i) and e.get('e', 'hp', i) > 0]
        up = [f for f in foes if f[2] not in (E_DOWN, E_GETUP)]
        near = [f for f in up if abs(f[0] - x) < 90 and abs(f[1] - y) < 40]
        fx = [(e.get('f', 'kind', i), e.get('f', 'x', i), e.get('f', 'y', i), e.get('f', 'vx', i)) for i in range(6) if e.get('f', 'active', i)]

        # in the air: kick when somebody is in reach
        if st in (P_JUMP, P_FLY):
            out = {'RIGHT'} if self.jump_dir > 0 else {'LEFT'} if self.jump_dir < 0 else set()
            if st == P_JUMP and any(10 <= (f[0] - x) * (-1 if left else 1) <= 70 and abs(f[1] - y) <= 7 for f in up): out |= self.tap('B')
            return out

        # mutant power: when surrounded, on the boss, or in need
        if self.cool: self.cool -= 1
        seen = [f for f in up if -10 < f[0] - cam < 330]
        if not self.cool and g('powers') and (len(seen) >= 3 or any(f[3] for f in seen) or (seen and hp < 4)):
            self.cool = 150
            return self.tap('A')

        # shots coming down this lane: step aside, or jump when it's too late for that
        for k, sx, sy, vx in fx:
            if k == SHOT and vx and (x - sx) * vx > 0 and abs(sy - y) < 15:
                t = (abs(x - sx) - 18) / abs(vx)
                if t < 5:
                    self.jump_dir = 0
                    return self.tap('C') if st in (P_IDLE, P_WALK, P_WALKUP) else set()
                if t < 26: return {'DOWN' if (y >= sy and y < 208) or y < 144 else 'UP'}

        # things to pick up, when nobody is close
        items = [(sx, sy) for k, sx, sy, _ in fx if ((k == HEALTH and hp < g('max_hp')) or k == ORB) and cam + 20 <= sx <= cam + 300]
        if items and not near:
            sx, sy = min(items, key=lambda q: abs(q[0] - x))
            out = set()
            if abs(sx - x) > 6: out.add('RIGHT' if sx > x else 'LEFT')
            if abs(sy - y) > 5: out.add('DOWN' if sy > y else 'UP')
            if out: return out
        self.stuck = self.stuck + 1 if x == self.was and not foes else 0; self.was = x
        if not up: return set() if foes else {'RIGHT'} if self.stuck < 30 else {'RIGHT', 'DOWN' if self.stuck // 45 % 2 else 'UP'}     # round what is in the way

        # the nearest one, the lane counting double. Blows reach 8 lanes, most of theirs start within 6: hit from beside their lane
        f = min(up, key=lambda f: abs(f[0] - x) + 2 * abs(f[1] - y) + (0 if cam < f[0] < cam + 320 else 60))
        dx, dy = f[0] - x, f[1] - y
        ahead = dx * (-1 if left else 1)
        if P_BLOW <= st < P_THROW: return self.tap('B') if ahead > -14 and self.r.random() < 0.7 else set()
        if self.r.random() < 0.02: self.side = -self.side
        if not 138 <= f[1] + self.side <= 214: self.side = -self.side
        want = f[1] + self.side
        if abs(dx) <= 54 and abs(dy) <= 8:
            return self.tap('B') if ahead >= 0 else {'RIGHT' if dx > 0 else 'LEFT'}
        if 70 < abs(dx) < 105 and abs(dy) < 7 and st in (P_IDLE, P_WALK) and self.r.random() < 0.06:
            self.jump_dir = 1 if dx > 0 else -1
            return self.tap('C')
        out = set()
        if abs(want - y) > 1: out.add('DOWN' if want > y else 'UP')
        if abs(dx) > 50 and (abs(dx) > 96 or abs(want - y) <= 3): out.add('RIGHT' if dx > 0 else 'LEFT')
        elif abs(dx) < 30 and abs(dy) > 12: out.add('LEFT' if dx > 0 else 'RIGHT')
        return out

    def pads(self, mode, t):
        out = set()
        if mode == PLAY: out = self.fight()
        elif mode == TITLE and t == 120: out = {'START'}
        elif mode == SELECT and t >= 90 and t % 24 == 0:
            cur = self.e.get('g', 'sel_p1')
            out = {'B'} if cur == self.hero else {'RIGHT'} if cur % 3 != self.hero % 3 else {'DOWN'}
        elif mode == OVER and t == 100: out = {'START'}
        self.last = out
        return ' '.join(out)


def ffmpeg():
    exe = shutil.which('ffmpeg')
    if exe: return exe
    import imageio_ffmpeg
    return imageio_ffmpeg.get_ffmpeg_exe()


class Recorder:
    """The console's own pictures, 4:3 like on a television, and its sound."""
    def __init__(self, path):
        self.path, self.dir, self.vid = path, tempfile.TemporaryDirectory(), None
        self.v, self.s = Path(self.dir.name) / 'v.mp4', Path(self.dir.name) / 'sound'
        self.snd = open(self.s, 'wb')

    def frame(self, e):
        raw, w, h, pitch = e.img
        if self.vid is None:
            fmt, size = ('bgr0', 4) if e.fmt == 1 else ('rgb565le', 2)
            self.size = w, h
            self.vid = subprocess.Popen(
                [ffmpeg(), '-y', '-loglevel', 'error', '-f', 'rawvideo', '-pix_fmt', fmt, '-s', f'{pitch // size}x{h}', '-r', str(FPS), '-i', '-',
                 '-vf', f'crop={w}:{h}:0:0,scale=iw*6:ih*6:flags=neighbor,scale=1440:1080:flags=area,setsar=1',
                 '-c:v', 'libx264', '-preset', 'veryfast', '-crf', '20', '-pix_fmt', 'yuv420p', str(self.v)], stdin=subprocess.PIPE)
        assert (w, h) == self.size, 'the picture changed its size'
        self.vid.stdin.write(raw)
        self.snd.write(b''.join(e.audio))

    def close(self):
        self.vid.stdin.close(); self.snd.close()
        if self.vid.wait(): raise SystemExit('ffmpeg failed')
        Path(self.path).parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([ffmpeg(), '-y', '-loglevel', 'error', '-i', str(self.v), '-f', 's16le', '-ar', '44100', '-ac', '2', '-i', str(self.s),
                        '-c:v', 'copy', '-c:a', 'aac', '-b:a', '192k', '-af', 'volume=2.5', '-movflags', '+faststart', str(self.path)], check=True)
        self.dir.cleanup()


def play(hero, seed, record=None, talk=False, limit=150000):
    e = Emu(); bot = Bot(e, hero, seed); rec = Recorder(record) if record else None
    out = dict(hero=hero, seed=seed, deaths=0, continues=0, damage=0, stages=0, done=False); final = 0
    mode, t, hp, lives = None, 0, 0, 0
    for f in range(limit):
        m = e.get('g', 'mode')
        if m != mode:
            if m == OVER: out['continues'] += 1
            if m == CLEAR and talk:
                print(f"  {f / FPS / 60:5.2f} min  stage {e.get('g', 'stage') + 1} cleared, lives {e.get('p', 'lives')}, score {e.get('p', 'score')}", flush=True)
            if m == CLEAR: out['stages'] = e.get('g', 'stage') + 1; final = e.get('p', 'score')
            mode, t = m, 0
        e.run(1, bot.pads(m, t)); t += 1
        if rec: rec.frame(e)
        e.audio.clear()
        if m == PLAY:
            n, l = e.get('p', 'hp'), e.get('p', 'lives')
            out['damage'] += max(0, hp - n); out['deaths'] += l < lives
            hp, lives = n, l
        if m == SCENE and out['stages'] == 8:       # the ending
            out['done'] = True; final = e.get('p', 'score')
            if not record or e.get('g', 'stage') != 7: break
    out.update(frames=f + 1, score=final if out['done'] else e.get('p', 'score'), stage=e.get('g', 'stage') + 1)
    if rec: rec.close()
    return out


def line(o):
    return (f"{NAMES[o['hero']]:12} seed {o['seed']:3}: {'finished' if o['done'] else 'stopped in stage %d' % o['stage']}, {o['frames'] / FPS / 60:.1f} min, "
            f"lives lost {o['deaths']}, continues {o['continues']}, damage {o['damage']}, score {o['score']}")


def job(a): return play(*a)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--hero', type=int, default=2); ap.add_argument('--seed', type=int, default=0)
    ap.add_argument('--record'); ap.add_argument('--search', type=int)
    a = ap.parse_args()
    if a.search:
        with ProcessPoolExecutor(12) as ex: res = list(ex.map(job, [(h, s) for s in range(a.search) for h in range(6)]))
        for o in sorted(res, key=lambda o: (not o['done'], o['continues'], o['deaths'], o['damage'])): print(line(o))
    else: print(line(play(a.hero, a.seed, a.record, True)))
