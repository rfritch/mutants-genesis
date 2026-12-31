"""The Genesis Z80 sound program, put together here with a tiny assembler that also counts the time.

It sends one sample to the DAC every 325 cycles (11,014 Hz) from a 256-byte ring buffer, and between two samples it either
  - copies one YM2612 register write that the 68000 left in a queue, or
  - mixes the next 16 samples of up to four streams into the ring: drums, two instruments with free pitch, sound effects.
The ring holds about 20 ms, so that the Z80 can stay away from the cartridge while the 68000 runs DMA. It must: on the console a Z80 that
reads the cartridge during DMA can spoil what the DMA reads and even the 68000's RAM. The 68000 raises the DMA flag; the Z80 says with
"at the cartridge" whether it is still busy there (render_commit in render.c looks at it).
Every byte from the cartridge costs the Z80 2 to 4 cycles more than from its own RAM (ROM_WAIT).

Z80 RAM:  1C00 register queue, 4 bytes each: port (0 or 2), register, value, -     1D00 ring buffer
  1F00 queue write position   1F01 DMA flag   1F02 at the cartridge   1F04-1F07 "new sample" flags   1F08 + 8*n new sample for stream n
       (bank, pointer, blocks of 16 samples, step fraction, step; on the effects stream a step of 0 means half speed)
  1F40 + 8*n playing   1F60 1F61 step remainders   1F62 ring write pointer   1F64 queue read pointer   1F70 silence"""

PERIOD, OUT_T, ROM_WAIT = 325, 26, 3
RATE = 3579545 / PERIOD
QUEUE, RING, V = 0x1C00, 0x1D00, 0x1F00
QWR, DMAF, BUSY, FLAG, NEW, CUR, ACC, WP, QRD, SIL = V, V + 1, V + 2, V + 4, V + 8, V + 0x40, V + 0x60, V + 0x62, V + 0x64, V + 0x70


class Asm:
    def __init__(self):
        self.b, self.t, self.lab, self.fix = bytearray(), 0, {}, []

    def i(self, t, *bs):                        # one instruction: time, bytes; ints above 255 are 16-bit addresses
        for x in bs:
            if isinstance(x, str):
                self.fix.append((len(self.b), x)); self.b += b"\0\0"
            elif x > 255:
                self.b += bytes((x & 255, x >> 8))
            else:
                self.b.append(x)
        self.t += t

    def label(self, n, t=None):
        assert n not in self.lab
        self.lab[n] = len(self.b)
        if t is not None: self.t = t

    def pad(self, n):                           # waste n cycles; A is lost
        while n > 0:
            if n % 4 and n >= 7: self.i(7, 0x3E, 0); n -= 7
            else: self.i(4, 0x00); n -= 4

    def out(self):                              # pad to the full period, then: exx / ld a,(hl) / ld (de),a / inc l / exx
        assert self.t <= PERIOD - OUT_T, self.t
        self.pad(PERIOD - OUT_T - self.t)
        self.i(0, 0xD9, 0x7E, 0x12, 0x2C, 0xD9); self.t = 0

    def safe(self, need):                       # A is free here; is there time for the next piece?
        if self.t + need > PERIOD - OUT_T: self.out()

    def join(self, t):                          # let paths of different length meet at the same moment
        if self.t > t: self.out()
        self.pad(t - self.t); self.t = t

    def done(self):
        for p, n in self.fix: self.b[p:p + 2] = self.lab[n].to_bytes(2, "little")
        return bytes(self.b)


def build():
    a = Asm(); i = a.i
    ld_a = lambda ad: i(13, 0x3A, ad)
    st_a = lambda ad: i(13, 0x32, ad)
    ld_hl = lambda ad: i(16, 0x2A, ad)
    st_hl = lambda ad: i(16, 0x22, ad)

    def lead():                                 # A = samples waiting in the ring
        ld_a(WP); i(4, 0xD9); i(4, 0x95); i(4, 0xD9)

    def bank(ad):
        a.safe(118); ld_a(ad); i(10, 0x21, 0x6000 & 255, 0x60)
        for _ in range(7): i(7, 0x77); i(4, 0x0F)
        i(4, 0xAF); i(7, 0x77); i(7, 0x77)

    def alive(n, skip):                         # leave when the stream has no blocks left
        ld_hl(CUR + 8 * n + 3); i(4, 0x7C); i(4, 0xB5); i(10, 0xCA, skip)

    def begin(n):
        a.safe(22); i(6, 0x2B); st_hl(CUR + 8 * n + 3); bank(CUR + 8 * n)

    def pointers(n):
        a.safe(36); ld_hl(CUR + 8 * n + 1); i(20, 0xED, 0x5B, WP)

    # ---- start
    i(4, 0xF3); i(10, 0x31, 0xF0, 0x1F)
    i(10, 0x21, 0x00, 0x1D); i(10, 0x01, 0x80, 0x00)            # fill ring and silence with 80
    a.label("FILL"); i(7, 0x71 if False else 0x36, 0x80); i(4, 0x2C); i(10, 0xC2, "FILL")
    i(10, 0x21, 0x70, 0x1F); i(7, 0x06, 16)
    a.label("FILL2"); i(7, 0x36, 0x80); i(4, 0x2C); i(13, 0x10, 0xFB)
    i(10, 0x21, 0x30, 0x1D); st_hl(WP); i(10, 0x21, 0x00, 0x1C); st_hl(QRD)
    i(4, 0xD9); i(10, 0x21, 0x00, 0x1D); i(10, 0x11, 0x01, 0x40); i(4, 0xD9)
    i(7, 0x3E, 0x2A); st_a(0x4000)

    # ---- one register write, if there is one
    E0 = 52
    a.label("SLOT", E0)
    ld_a(QWR); ld_hl(QRD); i(4, 0xBD); i(10, 0xCA, "NOFM"); nofm = a.t
    i(7, 0x16, 0x40); i(7, 0x5E); i(4, 0x2C); i(7, 0x7E); i(7, 0x12); i(4, 0x2C); i(4, 0x1C); i(7, 0x7E); i(7, 0x12)
    for _ in range(7): i(4, 0x00)               # the chip takes up to 67 cycles to store a value; a new address before that loses it
    i(4, 0x2C); i(4, 0x2C); i(4, 0x7D); st_a(QRD); i(7, 0x3E, 0x2A); st_a(0x4000)
    a.out()
    lead(); i(7, 0xFE, 64); i(10, 0xDA, "HURRY"); hurry = a.t
    i(10, 0xC3, "SLOT"); assert a.t == E0

    a.label("NOFM", nofm)
    ld_hl(FLAG); i(4, 0x7C); i(4, 0xB5); ld_hl(FLAG + 2); i(4, 0xB4); i(4, 0xB5); i(10, 0xC2, "CMD"); cmd = a.t
    lead(); i(7, 0xFE, 240); i(10, 0xD2, "UNDER"); under = a.t
    i(7, 0xFE, 209); i(10, 0xD2, "WAIT"); wait = a.t
    ld_a(DMAF); i(4, 0xB7); i(10, 0xC2, "WAIT2"); wait2 = a.t
    a.out(); i(10, 0xC3, "PROD")

    a.label("WAIT", wait); a.join(wait2)
    a.label("WAIT2", wait2); a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")
    a.label("HURRY", hurry); ld_a(DMAF); i(4, 0xB7); i(10, 0xC2, "WAIT3"); wait3 = a.t
    a.out(); i(10, 0xC3, "PROD")
    a.label("WAIT3", wait3); a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")
    a.label("UNDER", under)                     # the ring ran dry: start again a little ahead of the player
    i(4, 0xD9); i(4, 0x7D); i(4, 0xD9); i(7, 0xE6, 0xF0); i(7, 0xC6, 0x30); st_a(WP)
    a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")

    a.label("CMD", cmd)                         # new samples
    for n in range(4):
        a.safe(36); ld_a(FLAG + n); i(4, 0xB7); i(10, 0xCA, f"C{n}"); t = a.t
        a.safe(17); i(4, 0xAF); st_a(FLAG + n)
        a.safe(20); i(10, 0x21, (NEW + 8 * n) & 255, 0x1F); i(10, 0x11, (CUR + 8 * n) & 255, 0x1F)
        for _ in range(7): a.safe(16); i(16, 0xED, 0xA0)
        a.join(t); a.label(f"C{n}", t)
    a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")

    # ---- the next 16 samples. Drums fill the ring (unsigned), the others are added to it (signed)
    J = 20
    a.label("PROD", 10)
    i(7, 0x3E, 1); st_a(BUSY); ld_a(DMAF); i(4, 0xB7); i(10, 0xC2, "AWAY"); away = a.t      # say so first, then look: no gap between
    alive(0, "DSIL"); t0 = a.t
    begin(0); pointers(0)
    for _ in range(16): a.safe(16 + ROM_WAIT); i(16 + ROM_WAIT, 0xED, 0xA0)
    a.safe(16); st_hl(CUR + 1); a.join(J); a.t = 0; i(10, 0xC3, "DJ")
    a.label("DSIL", t0)
    i(10, 0x21, SIL & 255, 0x1F); i(20, 0xED, 0x5B, WP)
    for _ in range(16): a.safe(16); i(16, 0xED, 0xA0)
    a.join(J + 10)
    a.label("DJ", J + 10)

    for n in (1, 2):
        end = f"E{n}"; t = a.t
        if n == 2: lead(); i(7, 0xFE, 48); i(10, 0xDA, "LATE"); late = a.t   # short of time: the second instrument waits
        alive(n, end); t = a.t
        begin(n)
        a.safe(21); ld_a(CUR + 8 * n + 6); i(8, 0xDD, 0x67)          # ld ixh,a
        a.safe(17); ld_a(CUR + 8 * n + 5); i(4, 0x47)
        a.safe(17); ld_a(ACC + n - 1); i(4, 0x4F)
        pointers(n)
        for _ in range(16):
            a.safe(68 + ROM_WAIT)
            i(7, 0x1A); i(7 + ROM_WAIT, 0x86); i(7, 0x12); i(4, 0x1C)           # ring += sample
            i(4, 0x79); i(4, 0x80); i(4, 0x4F)                       # pointer += step
            i(4, 0x7D); i(8, 0xDD, 0x8C); i(4, 0x6F); i(4, 0x7C); i(7, 0xCE, 0); i(4, 0x67)
        a.safe(33); i(4, 0x79); st_a(ACC + n - 1); st_hl(CUR + 8 * n + 1)
        a.join(t); a.label(end, t)

    e2 = a.t
    alive(3, "E3"); t = a.t
    begin(3); pointers(3)
    a.safe(27); ld_a(CUR + 30); i(4, 0xB7); i(10, 0xCA, "HALF"); half = a.t
    for _ in range(16): a.safe(31 + ROM_WAIT); i(7, 0x1A); i(7 + ROM_WAIT, 0x86); i(7, 0x12); i(4, 0x1C); i(6, 0x23)
    a.safe(16); st_hl(CUR + 25)
    a.join(t); a.label("E3", t)
    e3 = a.t
    a.safe(17); i(4, 0xAF); st_a(BUSY)
    a.safe(33); ld_a(WP); i(7, 0xC6, 16); st_a(WP)
    a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")
    a.label("AWAY", away); i(4, 0xAF); st_a(BUSY); a.out(); a.pad(E0 - 10); i(10, 0xC3, "SLOT")
    a.label("LATE", late); a.pad(e2 - 10 - late); i(10, 0xC3, "E2")
    a.label("HALF", half)                       # step 0: every sample counts twice (deep effects, stored at half the rate)
    for _ in range(8):
        for _ in range(2): a.safe(25 + ROM_WAIT); i(7, 0x1A); i(7 + ROM_WAIT, 0x86); i(7, 0x12); i(4, 0x1C)
        a.safe(6); i(6, 0x23)
    a.safe(16); st_hl(CUR + 25)
    a.join(e3 - 10); i(10, 0xC3, "E3")
    code = a.done()
    build.labels = a.lab
    assert len(code) < QUEUE, len(code)
    return code


if __name__ == "__main__":
    print(len(build()), "bytes,", round(RATE), "Hz")
