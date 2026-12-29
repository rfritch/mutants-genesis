/* Runs the arcade board's own sound program (Z80, 065-a01) and records what it writes to the YM2151 and the K054539.
 *   soundlog <program> <samples> <seconds> <latch1> <latch2> <out>
 * Record: u32 time in 1/1000 s * 16, u8 kind (0 = YM2151, 1 = K054539 key on, 2 = key off, 3 = volume, 4-6 = pitch), u8 register / channel, u8 value, u8 0,
 * and for a key on: u32 sample address, u32 pitch, u8 volume, u8 pan, u8 type, u8 flags, u32 loop address. All little endian. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

#define CLK 8000000.0
static u8 rom[0x20000], *pcm, ram[0x2000], k[0x230], bank, latch1, latch2;
static u32 pcmlen;
static u64 cyc;
static FILE *out;

/* ---- registers */
static u8 A, F, B, C, D, E, H, L, A2, F2, B2, C2, D2, E2, H2, L2, IXH, IXL, IYH, IYL, I, R, iff1, iff2, halted;
static u16 SP, PC;
enum { SF = 128, ZF = 64, YF = 32, HF = 16, XF = 8, PF = 4, NF = 2, CF = 1 };
static u8 par[256];

/* ---- YM2151 timers */
static u8 yreg, ycnt, ystat; static u16 ta; static u8 tb; static u64 ta_at, tb_at;
static u64 ta_len(void) { return (u64)((1024 - ta) * 64) * 2; }     /* chip clock 4 MHz, CPU 8 MHz */
static u64 tb_len(void) { return (u64)((256 - tb) * 1024) * 2; }
static void stamp(u8 kind, u8 r, u8 v) { u32 t = (u32)(cyc / (CLK / 16000)); u8 b[8] = { t, t >> 8, t >> 16, t >> 24, kind, r, v, 0 }; fwrite(b, 1, 8, out); }

static void ym_w(u8 r, u8 v) {
    if (r == 0x10) ta = (u16)((ta & 3) | v << 2);
    else if (r == 0x11) ta = (u16)((ta & 0x3FC) | (v & 3));
    else if (r == 0x12) tb = v;
    else if (r == 0x14) {
        if (v & 0x10) ystat &= ~1;
        if (v & 0x20) ystat &= ~2;
        if ((v & 1) && !(ycnt & 1)) ta_at = cyc + ta_len();
        if ((v & 2) && !(ycnt & 2)) tb_at = cyc + tb_len();
        ycnt = v;
    } else stamp(0, r, v);
}
static u8 ym_r(void) {
    while ((ycnt & 1) && cyc >= ta_at) { if (ycnt & 4) ystat |= 1; ta_at += ta_len(); }
    while ((ycnt & 2) && cyc >= tb_at) { if (ycnt & 8) ystat |= 2; tb_at += tb_len(); }
    return ystat;
}

/* ---- K054539: only the bookkeeping, for the program to see which voices have ended */
static u8 kact; static double kpos[8]; static u64 klast; static u32 rdptr; static u64 nmi_at; static int nmi;
static void k_run(void) {
    double n = (double)(cyc - klast) * 48000.0 / CLK; klast = cyc;
    for (int c = 0; c < 8; c++) if (kact >> c & 1) {
        u8 *r = k + c * 32, ty = k[0x200 + c * 2] & 0xC;
        u32 base = r[12] | r[13] << 8 | r[14] << 16, d = r[0] | r[1] << 8 | r[2] << 16;
        double from = kpos[c], to = from + n * d / 65536.0;
        int bytes = ty == 4 ? 2 : 1;
        for (u32 i = (u32)from; i < (u32)to; i++) {
            u32 a = ty == 8 ? base + i / 2 : base + i * bytes;
            u8 v = a < pcmlen ? pcm[a] : 0x80;
            if (ty == 8 ? v == 0x88 : ty == 4 ? (v == 0 && pcm[a + 1] == 0x80) : v == 0x80) {
                if (!(k[0x201 + c * 2] & 1)) kact &= ~(1 << c);
                to = 0; break;
            }
        }
        kpos[c] = to;
    }
}
static void k_w(u16 r, u8 v) {
    k_run();
    if (r >= 0x230) return;
    if (r == 0x214) {
        for (int c = 0; c < 8; c++) if (v >> c & 1) {
            u8 *q = k + c * 32; kact |= 1 << c; kpos[c] = 0;
            stamp(1, c, v);
            u8 b[16] = { q[12], q[13], q[14], 0, q[0], q[1], q[2], 0, q[3], q[5], k[0x200 + c * 2], k[0x201 + c * 2], q[8], q[9], q[10], 0 };
            fwrite(b, 1, 16, out);
        }
    } else if (r == 0x215) { for (int c = 0; c < 8; c++) if (v >> c & 1) { kact &= ~(1 << c); stamp(2, c, v); } }
    else if (r == 0x22e) rdptr = 0;
    else if (r == 0x22f && (v & 0x20) && !(k[r] & 0x20)) nmi_at = cyc;
    k[r] = v;
    if (r < 0x100 && (kact >> (r >> 5) & 1)) { if ((r & 31) == 3) stamp(3, r >> 5, v); else if ((r & 31) < 3) stamp(4 + (r & 31), r >> 5, v); }
}
static u8 k_r(u16 r) {
    k_run();
    if (r == 0x22c) return kact;
    if (r == 0x22d) { u8 v = 0; if (k[0x22f] & 0x10 && k[0x22e] != 0x80) { u32 a = 0x20000 * k[0x22e] + rdptr; v = a < pcmlen ? pcm[a] : 0; } rdptr = (rdptr + 1) & 0x1FFFF; return v; }
    return r < 0x230 ? k[r] : 0;
}

static u8 rd(u16 a) {
    if (a < 0x8000) return rom[a];
    if (a < 0xC000) return rom[(bank & 7) * 0x4000 + (a & 0x3FFF)];
    if (a < 0xE000) return ram[a & 0x1FFF];
    if (a < 0xE230) return k_r(a - 0xE000);
    if (a >= 0xE800 && a < 0xF000) return ym_r();
    if (a == 0xF002) return latch1;
    if (a == 0xF003) return latch2;
    return 0;
}
static void wr(u16 a, u8 v) {
    if (a >= 0xC000 && a < 0xE000) ram[a & 0x1FFF] = v;
    else if (a >= 0xE000 && a < 0xE230) k_w(a - 0xE000, v);
    else if (a >= 0xE800 && a < 0xF000) { if (a & 1) ym_w(yreg, v); else yreg = v; }
    else if (a == 0xF800) bank = v;
}

static u8 fe(void) { return rd(PC++); }
static u16 fe2(void) { u8 l = fe(); return (u16)(l | fe() << 8); }
static void push(u16 v) { wr(--SP, v >> 8); wr(--SP, v & 255); }
static u16 pop(void) { u8 l = rd(SP++); return (u16)(l | rd(SP++) << 8); }
static u8 sz(u8 v) { return (v & (SF | YF | XF)) | (v ? 0 : ZF); }

static void alu(int op, u8 v) {
    int r, c = F & CF;
    switch (op) {
        case 0: case 1: r = A + v + (op ? c : 0);
            F = sz(r) | ((A ^ v ^ r) & HF) | (((A ^ r) & (v ^ r) & 128) ? PF : 0) | (r > 255 ? CF : 0); A = r; break;
        case 2: case 3: case 7: r = A - v - (op == 3 ? c : 0);
            F = sz(r) | NF | ((A ^ v ^ r) & HF) | (((A ^ v) & (A ^ r) & 128) ? PF : 0) | (r < 0 ? CF : 0); if (op != 7) A = r; break;
        case 4: A &= v; F = sz(A) | HF | par[A]; break;
        case 5: A ^= v; F = sz(A) | par[A]; break;
        case 6: A |= v; F = sz(A) | par[A]; break;
    }
}
static u8 inc(u8 v) { v++; F = (F & CF) | sz(v) | ((v & 15) ? 0 : HF) | (v == 0x80 ? PF : 0); return v; }
static u8 dec(u8 v) { v--; F = (F & CF) | NF | sz(v) | ((v & 15) == 15 ? HF : 0) | (v == 0x7F ? PF : 0); return v; }
static u8 rot(int op, u8 v) {
    u8 c = F & CF, r = 0, o = 0;
    switch (op) {
        case 0: o = v >> 7; r = v << 1 | o; break;      case 1: o = v & 1; r = v >> 1 | o << 7; break;
        case 2: o = v >> 7; r = v << 1 | c; break;      case 3: o = v & 1; r = v >> 1 | c << 7; break;
        case 4: o = v >> 7; r = v << 1; break;          case 5: o = v & 1; r = v >> 1 | (v & 128); break;
        case 6: o = v >> 7; r = v << 1 | 1; break;      case 7: o = v & 1; r = v >> 1; break;
    }
    F = sz(r) | par[r] | o; return r;
}

static int idx;     /* 0 HL, 1 IX, 2 IY */
static u16 hl(void) { return idx == 0 ? H << 8 | L : idx == 1 ? IXH << 8 | IXL : IYH << 8 | IYL; }
static void set_hl(u16 v) { u8 h = v >> 8, l = v; if (!idx) { H = h; L = l; } else if (idx == 1) { IXH = h; IXL = l; } else { IYH = h; IYL = l; } }
static u16 mem(void) { if (!idx) return H << 8 | L; cyc += 8; int8_t d = fe(); return hl() + d; }
static u8 get(int r, int plain) {
    switch (r) { case 0: return B; case 1: return C; case 2: return D; case 3: return E;
        case 4: return plain || !idx ? H : hl() >> 8; case 5: return plain || !idx ? L : hl() & 255; case 7: return A; }
    return 0;
}
static void put(int r, u8 v, int plain) {
    switch (r) { case 0: B = v; break; case 1: C = v; break; case 2: D = v; break; case 3: E = v; break;
        case 4: if (plain || !idx) H = v; else set_hl((hl() & 255) | v << 8); break;
        case 5: if (plain || !idx) L = v; else set_hl((hl() & 0xFF00) | v); break; case 7: A = v; break; }
}
static u16 rp(int p) { return p == 0 ? B << 8 | C : p == 1 ? D << 8 | E : p == 2 ? hl() : SP; }
static void srp(int p, u16 v) { if (p == 0) { B = v >> 8; C = v; } else if (p == 1) { D = v >> 8; E = v; } else if (p == 2) set_hl(v); else SP = v; }
static int cond(int c) { static const u8 m[4] = { ZF, CF, PF, SF }; return !!(F & m[c >> 1]) == (c & 1); }

static void step(void);
static void op_ed(void) {
    u8 o = fe(); int y = o >> 3 & 7, p = y >> 1; cyc += 4;
    idx = 0;
    if (o >= 0x40 && o < 0x80) switch (o & 7) {
        case 0: put(y, 0xFF, 1); F = (F & CF) | sz(0xFF) | par[0xFF]; break;
        case 1: break;
        case 2: { u32 a = hl(), b = rp(p), c = F & CF, r; cyc += 7;
            if (y & 1) { r = a + b + c; F = ((a ^ b ^ r) >> 8 & HF) | (((a ^ r) & (b ^ r) & 0x8000) ? PF : 0) | (r >> 16 & 1); }
            else { r = a - b - c; F = NF | ((a ^ b ^ r) >> 8 & HF) | (((a ^ b) & (a ^ r) & 0x8000) ? PF : 0) | (r >> 16 & 1); }
            F |= (r >> 8 & SF) | ((r & 0xFFFF) ? 0 : ZF); set_hl(r); break; }
        case 3: { u16 a = fe2(); cyc += 12; if (y & 1) { u8 l = rd(a); srp(p, l | rd(a + 1) << 8); } else { wr(a, rp(p)); wr(a + 1, rp(p) >> 8); } break; }
        case 4: { u8 v = A; A = 0; alu(2, v); break; }
        case 5: PC = pop(); iff1 = iff2; cyc += 6; break;
        case 6: break;
        case 7: if (y == 0) I = A; else if (y == 1) R = A; else if (y == 2 || y == 3) { A = y == 2 ? I : R; F = (F & CF) | sz(A) | (iff2 ? PF : 0); }
            else if (y == 4) { u8 v = rd(hl()); wr(hl(), A << 4 | v >> 4); A = (A & 0xF0) | (v & 15); F = (F & CF) | sz(A) | par[A]; }
            else if (y == 5) { u8 v = rd(hl()); wr(hl(), v << 4 | (A & 15)); A = (A & 0xF0) | v >> 4; F = (F & CF) | sz(A) | par[A]; }
            break;
    } else if (o >= 0xA0 && (o & 7) < 4 && o < 0xC0) {
        int d = (y & 1) ? -1 : 1, rep = y >= 6; u16 bc = B << 8 | C;
        cyc += 8;
        if ((o & 7) == 0) { u16 de = D << 8 | E; wr(de, rd(hl())); set_hl(hl() + d); de += d; D = de >> 8; E = de; bc--;
            B = bc >> 8; C = bc; F = (F & (SF | ZF | CF)) | (bc ? PF : 0); if (rep && bc) { PC -= 2; cyc += 5; } }
        else if ((o & 7) == 1) { u8 v = rd(hl()), r = A - v; set_hl(hl() + d); bc--; B = bc >> 8; C = bc;
            F = (F & CF) | NF | sz(r) | ((A ^ v ^ r) & HF) | (bc ? PF : 0); if (rep && bc && r) { PC -= 2; cyc += 5; } }
        else { set_hl(hl() + d); B--; F = sz(B) | NF; if (rep && B) PC -= 2; }
    }
}
static void op_cb(void) {
    u16 a = 0; int m = idx != 0;
    if (m) { int8_t d = fe(); a = hl() + d; cyc += 8; }
    u8 o = fe(); int y = o >> 3 & 7, z = o & 7; cyc += 4;
    if (!m && z == 6) { a = H << 8 | L; m = 1; cyc += 4; }
    u8 v = m ? rd(a) : get(z, 1);
    if (m) cyc += 4;
    switch (o >> 6) {
        case 0: v = rot(y, v); break;
        case 1: { u8 t = v & (1 << y); F = (F & CF) | HF | (t & SF) | (t ? 0 : ZF | PF); return; }
        case 2: v &= ~(1 << y); break;
        case 3: v |= 1 << y; break;
    }
    if (m) { wr(a, v); if (idx && z != 6) put(z, v, 1); } else put(z, v, 1);
}

static void step(void) {
    idx = 0;
    if (halted) { cyc += 4; return; }
    u8 o = fe(); cyc += 4; R++;
    while (o == 0xDD || o == 0xFD) { idx = o == 0xDD ? 1 : 2; o = fe(); cyc += 4; }
    if (o == 0xED) { op_ed(); return; }
    if (o == 0xCB) { op_cb(); return; }
    int y = o >> 3 & 7, z = o & 7, p = y >> 1;
    switch (o >> 6) {
        case 0: switch (z) {
            case 0:
                if (y == 1) { u8 t = A; A = A2; A2 = t; t = F; F = F2; F2 = t; }
                else if (y == 2) { int8_t d = fe(); cyc += 4; if (--B) { PC += d; cyc += 5; } }
                else if (y >= 3) { int8_t d = fe(); cyc += 3; if (y == 3 || cond(y - 4)) { PC += d; cyc += 5; } }
                break;
            case 1: if (y & 1) { u32 a = hl(), b = rp(p), r = a + b; F = (F & (SF | ZF | PF)) | ((a ^ b ^ r) >> 8 & HF) | (r >> 16); set_hl(r); cyc += 7; }
                else { srp(p, fe2()); cyc += 6; } break;
            case 2: switch (y) {
                case 0: wr(B << 8 | C, A); cyc += 3; break;    case 1: A = rd(B << 8 | C); cyc += 3; break;
                case 2: wr(D << 8 | E, A); cyc += 3; break;    case 3: A = rd(D << 8 | E); cyc += 3; break;
                case 4: { u16 a = fe2(); wr(a, hl()); wr(a + 1, hl() >> 8); cyc += 12; break; }
                case 5: { u16 a = fe2(); u8 l = rd(a); set_hl(l | rd(a + 1) << 8); cyc += 12; break; }
                case 6: wr(fe2(), A); cyc += 9; break;         case 7: A = rd(fe2()); cyc += 9; break; } break;
            case 3: srp(p, rp(p) + ((y & 1) ? -1 : 1)); cyc += 2; break;
            case 4: case 5: if (y == 6) { u16 a = mem(); u8 v = rd(a); wr(a, z == 4 ? inc(v) : dec(v)); cyc += 7; }
                else put(y, z == 4 ? inc(get(y, 0)) : dec(get(y, 0)), 0); break;
            case 6: if (y == 6) { u16 a = mem(); wr(a, fe()); cyc += 6; } else { put(y, fe(), 0); cyc += 3; } break;
            case 7:
                if (y < 4) { u8 f = F & (SF | ZF | PF); A = rot(y, A); F = f | (F & CF); }
                else if (y == 4) { u8 a = A, c = F & CF, n = F & NF; int d = 0; if ((F & HF) || (a & 15) > 9) d |= 6; if (c || a > 0x99) { d |= 0x60; c = 1; }
                    A = n ? a - d : a + d; F = sz(A) | par[A] | n | c | ((a ^ A) & HF); }
                else if (y == 5) { A = ~A; F |= HF | NF; }
                else if (y == 6) F = (F & (SF | ZF | PF)) | CF;
                else F = (F & (SF | ZF | PF)) | ((F & CF) ? HF : CF);
                break;
        } break;
        case 1:
            if (o == 0x76) { halted = 1; break; }
            if (y == 6) { u16 a = mem(); wr(a, get(z, 1)); cyc += 3; }
            else if (z == 6) { put(y, rd(mem()), 1); cyc += 3; }
            else put(y, get(z, 0), 0);
            break;
        case 2: if (z == 6) { alu(y, rd(mem())); cyc += 3; } else alu(y, get(z, 0)); break;
        case 3: switch (z) {
            case 0: cyc++; if (cond(y)) { PC = pop(); cyc += 6; } break;
            case 1: if (!(y & 1)) { u16 v = pop(); cyc += 6; if (p == 3) { A = v >> 8; F = v; } else srp(p, v); }
                else if (p == 0) { PC = pop(); cyc += 6; }
                else if (p == 1) { u8 t;
#define X(a, b) t = a; a = b; b = t;
                    X(B, B2) X(C, C2) X(D, D2) X(E, E2) X(H, H2) X(L, L2) }
                else if (p == 2) PC = hl(); else { SP = hl(); cyc += 2; } break;
            case 2: { u16 a = fe2(); cyc += 6; if (cond(y)) PC = a; break; }
            case 3: if (y == 0) { PC = fe2(); cyc += 6; } else if (y == 2) { fe(); cyc += 7; } else if (y == 3) { fe(); A = 0xFF; cyc += 7; }
                else if (y == 4) { u16 v = pop(); push(hl()); set_hl(v); cyc += 15; }
                else if (y == 5) { u8 t = D; D = H; H = t; t = E; E = L; L = t; }
                else if (y == 6) iff1 = iff2 = 0; else iff1 = iff2 = 1; break;
            case 4: { u16 a = fe2(); cyc += 6; if (cond(y)) { push(PC); PC = a; cyc += 7; } break; }
            case 5: if (!(y & 1)) { push(p == 3 ? A << 8 | F : rp(p)); cyc += 7; } else { u16 a = fe2(); push(PC); PC = a; cyc += 13; } break;
            case 6: alu(y, fe()); cyc += 3; break;
            case 7: push(PC); PC = y * 8; cyc += 7; break;
        } break;
    }
}

static void irq(void) { halted = 0; iff1 = iff2 = 0; push(PC); PC = 0x38; cyc += 13; }

int main(int c, char **v) {
    if (c < 7) return 1;
    FILE *f = fopen(v[1], "rb"); fread(rom, 1, sizeof rom, f); fclose(f);
    f = fopen(v[2], "rb"); fseek(f, 0, SEEK_END); pcmlen = ftell(f); rewind(f); pcm = calloc(pcmlen + 16, 1); fread(pcm, 1, pcmlen, f); fclose(f);
    double sec = atof(v[3]);
    out = fopen(v[6], "wb");
    for (int i = 0; i < 256; i++) { int n = 0; for (int b = 0; b < 8; b++) n += i >> b & 1; par[i] = (n & 1) ? 0 : PF; }
    u64 start = (u64)(CLK * 1.0), end = start + (u64)(CLK * sec); int sent = 0;
    while (cyc < end) {
        if (!sent && cyc >= start && iff1) {
            latch1 = strtol(v[4], 0, 0); latch2 = strtol(v[5], 0, 0); sent = 1; irq();
        }
        if (k[0x22f] & 0x20 && cyc >= nmi_at) {
            nmi_at += (u64)(CLK / ((38 + k[0x227]) * (18432000.0 / 384 / 14400))); halted = 0; iff2 = iff1; iff1 = 0; push(PC); PC = 0x66; cyc += 11;
        }
        step();
    }
    fclose(out);
    (void)nmi;
    return sent ? 0 : 2;
}
