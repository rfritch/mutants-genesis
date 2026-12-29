"""Runs the ROM in an emulator core (PicoDrive) without a window: pictures, two pads, memory by C symbol name."""
import ctypes as C, os, re, shutil, subprocess, sys
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
CORE = Path(os.environ.get('PICODRIVE') or sys.exit('Set PICODRIVE to the path of picodrive_libretro (.dll, .so)'))
NM = shutil.which('m68k-elf-nm', path=os.environ.get('GCC_BIN', '') + os.pathsep + os.environ.get('PATH', ''))
B = dict(B=0, A=1, MODE=2, START=3, UP=4, DOWN=5, LEFT=6, RIGHT=7, C=8)  # console button -> libretro number


class GameInfo(C.Structure): _fields_ = [('path', C.c_char_p), ('data', C.c_void_p), ('size', C.c_size_t), ('meta', C.c_char_p)]


def layouts():
    """Offsets of every field of the structs in engine.h (68000 rules: words and longs on even addresses)."""
    out = {}
    size = {'uint8_t': 1, 'int8_t': 1, 'uint16_t': 2, 'int16_t': 2, 'uint32_t': 4, 'int32_t': 4}
    for body, name in re.findall(r'typedef struct \{(.*?)\} (\w+);', (ROOT / 'md/engine.h').read_text(), re.S):
        off, f = 0, {}
        for ty, names in re.findall(r'(u?int\d+_t)\s+([^;]+);', re.sub(r'/\*.*?\*/', '', body, flags=re.S)):
            for nm in names.split(','):
                m = re.match(r'\s*(\w+)(?:\[(\d+)\])?', nm)
                n = int(m[2]) if m[2] else 1
                if size[ty] > 1: off += off & 1
                f[m[1]] = (off, size[ty], ty[0] == 'i')
                off += size[ty] * n
        out[name] = (off + (off & 1), f)
    return out


class Emu:
    VARS = dict(g=('GameState', 'g_game'), p=('Player', 'g_players'), e=('Enemy', 'g_enemies'), f=('FxObj', 'g_fx'))

    def __init__(self, rom=ROOT / 'output/mutants.md', elf=ROOT / 'build/md.elf', core=CORE):
        self.pads = [set(), set()]; self.img = None; self.fmt = 0; self.audio = []
        self.d = d = C.CDLL(str(core)); self.dir = C.create_string_buffer(str(Path(rom).parent).encode())
        ENV = C.CFUNCTYPE(C.c_bool, C.c_uint, C.c_void_p); VID = C.CFUNCTYPE(None, C.c_void_p, C.c_uint, C.c_uint, C.c_size_t)
        AUD = C.CFUNCTYPE(None, C.c_int16, C.c_int16); AUB = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_size_t)
        POLL = C.CFUNCTYPE(None); INP = C.CFUNCTYPE(C.c_int16, C.c_uint, C.c_uint, C.c_uint, C.c_uint)

        def env(cmd, data):
            cmd &= 0xffff
            if cmd == 10: self.fmt = C.cast(data, C.POINTER(C.c_int))[0]; return True
            if cmd in (9, 31): C.cast(data, C.POINTER(C.c_void_p))[0] = C.addressof(self.dir); return True
            if cmd == 17: C.cast(data, C.POINTER(C.c_bool))[0] = False; return True
            return False

        def vid(p, w, h, pitch):
            if p: self.img = (C.string_at(p, pitch * h), w, h, pitch)

        def inp(port, dev, idx, i):
            if port > 1: return 0
            if i == 256: return sum(1 << B[k] for k in self.pads[port])
            return int(any(B[k] == i for k in self.pads[port]))

        def aub(p, n): self.audio.append(C.string_at(p, n * 4)); return n
        self.cb = [ENV(env), VID(vid), AUD(lambda l, r: None), AUB(aub), POLL(lambda: None), INP(inp)]
        d.retro_set_environment(self.cb[0]); d.retro_set_video_refresh(self.cb[1]); d.retro_set_audio_sample(self.cb[2])
        d.retro_set_audio_sample_batch(self.cb[3]); d.retro_set_input_poll(self.cb[4]); d.retro_set_input_state(self.cb[5])
        d.retro_init(); self.rom = Path(rom).read_bytes(); self.buf = C.create_string_buffer(self.rom, len(self.rom))
        gi = GameInfo(str(rom).encode(), C.addressof(self.buf), len(self.rom), None); d.retro_load_game.restype = C.c_bool
        assert d.retro_load_game(C.byref(gi)), 'game not accepted'
        d.retro_get_memory_data.restype = C.c_void_p; d.retro_get_memory_size.restype = C.c_size_t
        for port in (0, 1): d.retro_set_controller_port_device(port, 1)
        nm = subprocess.run([NM, str(elf)], capture_output=True, text=True).stdout
        self.sym = {p[2]: int(p[0], 16) & 0xffff for p in (l.split() for l in nm.splitlines()) if len(p) == 3 and p[0].lower().startswith('00ff')}
        self.lay = layouts()

    def run(self, n=1, pad='', pad2=''):
        self.pads = [set(pad.split()), set(pad2.split())]
        for _ in range(n): self.d.retro_run()

    def tap(self, pad='', pad2='', gap=4):
        self.run(3, pad, pad2); self.run(gap)

    def pic(self):
        raw, w, h, pitch = self.img
        if self.fmt == 1: return np.frombuffer(raw, np.uint8).reshape(h, pitch)[:, :w * 4].reshape(h, w, 4)[:, :, 2::-1].copy()
        a = np.frombuffer(raw, np.uint16).reshape(h, pitch // 2)[:, :w].astype(int)
        return np.stack([(a >> 11) * 255 // 31, (a >> 5 & 63) * 255 // 63, (a & 31) * 255 // 31], 2).astype(np.uint8)

    # Work RAM: PicoDrive keeps it as swapped 16-bit words
    def _ptr(self): return self.d.retro_get_memory_data(2)

    def peek(self, a, n, signed=False):
        return int.from_bytes(bytes(C.string_at(self._ptr() + ((a + i) ^ 1), 1)[0] for i in range(n)), 'big', signed=signed)

    def poke(self, a, n, v):
        for i, x in enumerate((v & ((1 << 8 * n) - 1)).to_bytes(n, 'big')): C.memset(self._ptr() + ((a + i) ^ 1), x, 1)

    def _f(self, v, field, i):
        struct, var = self.VARS[v]; size, f = self.lay[struct]; off, n, s = f[field]
        return self.sym[var] + i * size + off, n, s

    def get(self, v, field, i=0): return self.peek(*self._f(v, field, i))
    def set(self, v, field, val, i=0): a, n, _ = self._f(v, field, i); self.poke(a, n, val)
