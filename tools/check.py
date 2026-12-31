"""Play one stage from start to boss with the simple bot and report: time needed, frames the game was too slow for,
damage taken, anything odd.   check.py <stage 0-7> [hero 0-5] [partner 0-5 or -] [picture.png]"""
import sys
from look import *

stage, hero = int(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 2
p2 = int(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3] != '-' else None
e = start(stage, hero, p2)
vb = e.sym['vblank_count']; c0, b0 = e.peek(e.sym['commit_late'], 2), e.peek(e.sym['commit_busy'], 2)
v0, f0, f, lost, slow, waves, worst, pics, hurt = e.peek(vb, 4), e.get('g', 'frame'), 0, 0, 0, [], 0, [], 0
stuck, last = 0, None
while f < 36000 and e.get('g', 'mode') == 3:
    p0, p1 = bot(e, f), bot(e, f, 1) if p2 is not None else ''
    if f % 900 == 899: p0 = 'A'
    e.run(1, p0, p1); f += 1
    for i in (0, 1):
        hp = e.get('p', 'hp', i)
        if e.get('p', 'active', i) and 0 < hp < 5: hurt += 5; e.set('p', 'hp', hp + 5, i)
    late = (e.peek(vb, 4) - v0) - (e.get('g', 'frame') - f0)
    if late > lost: slow += 1; lost = late
    w = e.get('g', 'wave')
    if w != last: waves.append(f // 60); last = w
    if len(sys.argv) > 4 and f % 700 == 350: pics.append(e.pic())
print(f"stage {stage+1} hero {hero} partner {p2}: {'cleared' if e.get('g', 'mode') == 4 else 'NOT CLEARED, mode %d' % e.get('g', 'mode')}"
      f" in {f/60:.0f} s, {lost} of {f} frames lost, {e.peek(e.sym['commit_late'], 2) - c0} commits past the blank, {e.peek(e.sym['commit_busy'], 2) - b0} with the Z80 at the cartridge, health refilled {hurt}, waves at {waves}, score {e.get('p', 'score')}")
if pics:
    while len(pics) % 5: pics.append(pics[-1] * 0)
    Image.fromarray(np.vstack([np.hstack(pics[i:i + 5]) for i in range(0, len(pics), 5)])).save(sys.argv[4])
