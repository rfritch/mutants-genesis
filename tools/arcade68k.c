/* The arcade's 68000 and just enough of its board to run the game program: the reference the port is measured against.
 * Instruction counts, no exact cycles. Built and driven by arcade.py. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8; typedef int32_t s32; typedef int16_t s16; typedef int8_t s8;

static u8 mem[0x200000];            /* rom, ram, video memory: everything simply remembers what was written */
static u32 d[16], pc, usp_, irq_pend;
#define A(n) d[8 + (n)]
#define D(n) d[n]
static u32 cx, cn, cz, cv, cc, sr_hi;    /* cz: zero flag is set when cz == 0 */
static int stopped, dead;
static u32 dead_pc, dead_op, watch_pc, watch_hits, watch_mem, watch_val, watch_at;
static u32 hist[64]; static int hp;
u8 inputs[32];                      /* what is read at 0x10A000.. */
static u16 snd_q[256]; static int snd_n;

static u32 r8(u32 a) {
    a &= 0xFFFFFF;
    if (a >= 0x200000) return 0xFF;
    if (a >= 0x10A000 && a < 0x10A020) return inputs[a & 31];
    if (a >= 0x108054 && a < 0x108058) return 0;
    return mem[a];
}
static u32 r16(u32 a) { return r8(a) << 8 | r8(a + 1); }
static u32 r32(u32 a) { return r16(a) << 16 | r16(a + 2); }
static void w8(u32 a, u32 v) {
    a &= 0xFFFFFF;
    if (a < 0x100000 || a >= 0x200000) return;
    if (a == 0x10804D && snd_n < 256) snd_q[snd_n++] = (u16)(v & 0xFF);
    if (a == watch_mem && (u8)v == watch_val) { if (!watch_hits++) watch_at = pc; }
    mem[a] = (u8)v;
}
static void w16(u32 a, u32 v) { w8(a, v >> 8); w8(a + 1, v); }
static void w32(u32 a, u32 v) { w16(a, v >> 16); w16(a + 2, v); }
static u32 rd(u32 a, int s) { return s == 1 ? r8(a) : s == 2 ? r16(a) : r32(a); }
static void wr(u32 a, u32 v, int s) { if (s == 1) w8(a, v); else if (s == 2) w16(a, v); else w32(a, v); }
static u32 f16(void) { u32 v = r16(pc); pc += 2; return v; }
static u32 f32(void) { u32 v = r32(pc); pc += 4; return v; }
static const u32 MASK[5] = {0, 0xFF, 0xFFFF, 0, 0xFFFFFFFF}, MSB[5] = {0, 0x80, 0x8000, 0, 0x80000000};
static u32 sx(u32 v, int s) { return s == 1 ? (u32)(s32)(s8)v : s == 2 ? (u32)(s32)(s16)v : v; }

static u32 idx(u32 base) {
    u32 e = f16(), x = d[e >> 12];
    if (!(e & 0x800)) x = (u32)(s32)(s16)x;
    return base + x + (u32)(s32)(s8)e;
}
/* address of a memory operand */
static u32 ea(int m, int r, int s) {
    u32 a;
    int st = (s == 1 && r == 7) ? 2 : s;
    switch (m) {
        case 2: return A(r);
        case 3: a = A(r); A(r) += st; return a;
        case 4: A(r) -= st; return A(r);
        case 5: a = A(r); return a + (u32)(s32)(s16)f16();
        case 6: return idx(A(r));
        case 7:
            switch (r) {
                case 0: return (u32)(s32)(s16)f16();
                case 1: return f32();
                case 2: a = pc; return a + (u32)(s32)(s16)f16();
                case 3: return idx(pc);
            }
    }
    dead = 2; return 0;
}
static u32 get(int m, int r, int s) {
    if (m == 0) return D(r) & MASK[s];
    if (m == 1) return A(r) & MASK[s];
    if (m == 7 && r == 4) return s == 4 ? f32() : f16() & MASK[s];
    return rd(ea(m, r, s), s);
}
static void setd(int r, u32 v, int s) { D(r) = (D(r) & ~MASK[s]) | (v & MASK[s]); }
static void nz(u32 v, int s) { cn = (v & MSB[s]) != 0; cz = v & MASK[s]; cv = cc = 0; }
static u32 add(u32 a, u32 b, int s, u32 x) {        /* b + a */
    u32 r = (a + b + x) & MASK[s];
    a &= MASK[s]; b &= MASK[s];
    cc = cx = (((a & b) | ((a | b) & ~r)) & MSB[s]) != 0;
    cv = ((a ^ r) & (b ^ r) & MSB[s]) != 0;
    cn = (r & MSB[s]) != 0;
    return r;
}
static u32 sub(u32 a, u32 b, int s, u32 x) {        /* b - a */
    u32 r = (b - a - x) & MASK[s];
    a &= MASK[s]; b &= MASK[s];
    cc = cx = (((a & ~b) | ((a | ~b) & r)) & MSB[s]) != 0;
    cv = ((b ^ a) & (b ^ r) & MSB[s]) != 0;
    cn = (r & MSB[s]) != 0;
    return r;
}
static void cmp(u32 a, u32 b, int s) { u32 x = cx; cz = sub(a, b, s, 0); cx = x; }
static int cond(int c) {
    switch (c) {
        case 0: return 1; case 1: return 0;
        case 2: return !cc && cz; case 3: return cc || !cz;
        case 4: return !cc; case 5: return cc;
        case 6: return cz != 0; case 7: return cz == 0;
        case 8: return !cv; case 9: return cv;
        case 10: return !cn; case 11: return cn;
        case 12: return cn == cv; case 13: return cn != cv;
        case 14: return cz && cn == cv; default: return !cz || cn != cv;
    }
}
static u32 get_ccr(void) { return cx << 4 | cn << 3 | (cz == 0) << 2 | cv << 1 | cc; }
static void set_ccr(u32 v) { cx = v >> 4 & 1; cn = v >> 3 & 1; cz = !(v >> 2 & 1); cv = v >> 1 & 1; cc = v & 1; }
static u32 get_sr(void) { return sr_hi | get_ccr(); }
static void set_sr(u32 v) {
    u32 o = sr_hi; sr_hi = v & 0xA700; set_ccr(v);
    if ((o ^ sr_hi) & 0x2000) { u32 t = A(7); A(7) = usp_; usp_ = t; }
}
static void push32(u32 v) { A(7) -= 4; w32(A(7), v); }
static void except(int vec) {
    u32 s = get_sr();
    set_sr((s | 0x2000) & ~0x8000);
    push32(pc); A(7) -= 2; w16(A(7), s);
    pc = r32(vec * 4);
}

static void shift(int type, int left, u32 n, int r, int s) {
    u32 v = D(r) & MASK[s], m = MSB[s], bits = s * 8;
    u32 last = 0; cv = 0;
    if (n == 0) { nz(v, s); cc = (type == 2) ? cx : 0; return; }
    for (u32 i = 0; i < n; i++) {
        if (left) {
            last = (v & m) != 0;
            u32 in = type == 2 ? cx : type == 3 ? last : 0, o = v;
            v = (v << 1 | in) & MASK[s];
            if (type == 0 && ((o ^ v) & m)) cv = 1;
            if (type == 2) cx = last;
        } else {
            last = v & 1;
            u32 in = type == 0 ? (v & m) != 0 : type == 2 ? cx : type == 3 ? last : 0;
            v = v >> 1 | in << (bits - 1);
            if (type == 2) cx = last;
        }
    }
    setd(r, v, s);
    cn = (v & m) != 0; cz = v; cc = last;
    if (type < 2) cx = last;
}

static void bitop(int op, u32 bit, int m, int r) {
    if (m == 0) {
        bit &= 31; cz = D(r) & (1u << bit);
        if (op == 1) D(r) ^= 1u << bit; else if (op == 2) D(r) &= ~(1u << bit); else if (op == 3) D(r) |= 1u << bit;
    } else {
        bit &= 7;
        if (m == 7 && r == 4) { cz = f16() & (1u << bit); return; }
        u32 a = ea(m, r, 1), v = r8(a); cz = v & (1u << bit);
        if (op == 1) w8(a, v ^ 1u << bit); else if (op == 2) w8(a, v & ~(1u << bit)); else if (op == 3) w8(a, v | 1u << bit);
    }
}

/* one read-modify-write operand */
#define RMW(expr) do { if (m == 0) { u32 v = D(r) & MASK[s]; (void)v; u32 q_ = (expr); setd(r, q_, s); } \
                       else { u32 a_ = ea(m, r, s), v = rd(a_, s); (void)v; u32 q_ = (expr); wr(a_, q_, s); } } while (0)

static void step(void) {
    u32 at = pc, op;
    hist[hp++ & 63] = pc;
    if (pc == watch_pc) watch_hits++;
    op = f16();
    int m = op >> 3 & 7, r = op & 7, R = op >> 9 & 7, sz = op >> 6 & 3, s = sz == 0 ? 1 : sz == 1 ? 2 : 4;
    switch (op >> 12) {
        case 0: {
            if (op & 0x100) {
                if (m == 1) {       /* movep */
                    u32 a = A(r) + (u32)(s32)(s16)f16(); int k = op >> 6 & 3;
                    if (k == 0) setd(R, r8(a) << 8 | r8(a + 2), 2);
                    else if (k == 1) D(R) = r8(a) << 24 | r8(a + 2) << 16 | r8(a + 4) << 8 | r8(a + 6);
                    else if (k == 2) { w8(a, D(R) >> 8); w8(a + 2, D(R)); }
                    else { w8(a, D(R) >> 24); w8(a + 2, D(R) >> 16); w8(a + 4, D(R) >> 8); w8(a + 6, D(R)); }
                } else bitop(sz, D(R), m, r);
                return;
            }
            if (R == 4) { u32 b = f16(); bitop(sz, b, m, r); return; }
            u32 im = s == 4 ? f32() : f16() & MASK[s];
            if (m == 7 && r == 4) {     /* to ccr / sr */
                u32 v = s == 1 ? get_ccr() : get_sr();
                v = R == 0 ? v | im : R == 1 ? v & im : v ^ im;
                if (s == 1) set_ccr(v); else set_sr(v);
                return;
            }
            switch (R) {
                case 0: RMW((nz(v | im, s), v | im)); return;
                case 1: RMW((nz(v & im, s), v & im)); return;
                case 2: RMW((cz = sub(im, v, s, 0))); return;
                case 3: RMW((cz = add(im, v, s, 0))); return;
                case 5: RMW((nz(v ^ im, s), v ^ im)); return;
                case 6: cmp(im, get(m, r, s), s); return;
            }
            break;
        }
        case 1: case 2: case 3: {
            s = (op >> 12) == 1 ? 1 : (op >> 12) == 3 ? 2 : 4;
            u32 v = get(m, r, s); int M = op >> 6 & 7;
            if (M == 1) { A(R) = sx(v, s); return; }
            nz(v, s);
            if (M == 0) setd(R, v, s); else wr(ea(M, R, s), v, s);
            return;
        }
        case 4:
            if ((op & 0x1C0) == 0x1C0) { A(R) = ea(m, r, 4); return; }
            if ((op & 0x1C0) == 0x180) { if ((s16)get(m, r, 2) < 0 || (s16)get(m, r, 2) > (s16)D(R)) except(6); return; }
            switch (op >> 8 & 15) {
                case 0: if (sz == 3) { if (m == 0) setd(r, get_sr(), 2); else w16(ea(m, r, 2), get_sr()); return; }
                        { u32 oz = cz; RMW((v = sub(v, 0, s, cx))); cz = 0; if (m == 0) cz = D(r) & MASK[s]; cz |= oz; return; }
                case 2: RMW((nz(0, s), 0)); return;
                case 4: if (sz == 3) { set_ccr(get(m, r, 2)); return; } RMW((cz = sub(v, 0, s, 0))); return;
                case 6: if (sz == 3) { set_sr(get(m, r, 2)); return; } RMW((nz(~v, s), ~v)); return;
                case 8:
                    if (sz == 0) break;     /* nbcd */
                    if (sz == 1) { if (m == 0) { D(r) = D(r) >> 16 | D(r) << 16; nz(D(r), 4); } else push32(ea(m, r, 4)); return; }
                    if (m == 0) { if (sz == 2) { setd(r, (u32)(s32)(s8)D(r), 2); nz(D(r), 2); } else { D(r) = (u32)(s32)(s16)D(r); nz(D(r), 4); } return; }
                    { u32 l = f16(), a; s = sz == 2 ? 2 : 4;
                      if (m == 4) { a = A(r); for (int i = 0; i < 16; i++) if (l >> i & 1) { a -= s; wr(a, d[15 - i], s); } A(r) = a; }
                      else { a = ea(m, r, s); for (int i = 0; i < 16; i++) if (l >> i & 1) { wr(a, d[i], s); a += s; } }
                      return; }
                case 10: if (sz == 3) { if (op == 0x4AFC) break; RMW((nz(v, 1), v | 0x80)); return; } nz(get(m, r, s), s); return;
                case 12: { u32 l = f16(); s = sz == 2 ? 2 : 4; u32 a = m == 3 ? A(r) : ea(m, r, s);
                           for (int i = 0; i < 16; i++) if (l >> i & 1) { d[i] = sx(rd(a, s), s); a += s; }
                           if (m == 3) A(r) = a;
                           return; }
                case 14:
                    if (sz == 1) {
                        if (m <= 1) { except(32 + (op & 15)); return; }
                        if (m == 2) { push32(A(r)); A(r) = A(7); A(7) += (u32)(s32)(s16)f16(); return; }
                        if (m == 3) { A(7) = A(r); A(r) = r32(A(7)); A(7) += 4; return; }
                        if (m == 4) { usp_ = A(r); return; }
                        if (m == 5) { A(r) = usp_; return; }
                        switch (op & 0x3F) {
                            case 0x30: case 0x31: return;
                            case 0x32: set_sr(f16()); stopped = 1; return;
                            case 0x33: { u32 v = r16(A(7)); u32 p = r32(A(7) + 2); A(7) += 6; set_sr(v); pc = p; return; }
                            case 0x35: pc = r32(A(7)); A(7) += 4; return;
                            case 0x37: set_ccr(r16(A(7))); A(7) += 2; pc = r32(A(7)); A(7) += 4; return;
                        }
                    }
                    if (sz == 2) { u32 a = ea(m, r, 4); push32(pc); pc = a; return; }
                    if (sz == 3) { pc = ea(m, r, 4); return; }
            }
            break;
        case 5:
            if (sz == 3) {
                int c = cond(op >> 8 & 15);
                if (m == 1) { u32 b = pc; s32 o = (s16)f16(); if (!c) { u32 n = (D(r) - 1) & 0xFFFF; setd(r, n, 2); if (n != 0xFFFF) pc = b + o; } return; }
                s = 1; if (m == 0) setd(r, c ? 0xFF : 0, 1); else w8(ea(m, r, 1), c ? 0xFF : 0);
                return;
            }
            { u32 q = R ? R : 8;
              if (m == 1) { A(r) += (op & 0x100) ? 0 - q : q; return; }
              if (op & 0x100) RMW((cz = sub(q, v, s, 0))); else RMW((cz = add(q, v, s, 0)));
              return; }
        case 6: {
            u32 b = pc; s32 o = (s8)op; if (o == 0) o = (s16)f16();
            int c = op >> 8 & 15;
            if (c == 1) { push32(pc); pc = b + o; } else if (cond(c)) pc = b + o;
            return;
        }
        case 7: D(R) = (u32)(s32)(s8)op; nz(D(R), 4); return;
        case 8: case 12: {
            int and = (op >> 12) == 12;
            if (sz == 3) {
                u32 v = get(m, r, 2);
                if (and) { D(R) = (op & 0x100) ? (u32)((s32)(s16)D(R) * (s16)v) : (D(R) & 0xFFFF) * v; nz(D(R), 4); return; }
                if (!v) { except(5); return; }
                if (op & 0x100) { s32 q = (s32)D(R) / (s16)v, e = (s32)D(R) % (s16)v; if (q != (s16)q) { cv = 1; return; } D(R) = (u32)(e << 16) | (q & 0xFFFF); nz(q, 2); }
                else { u32 q = D(R) / v, e = D(R) % v; if (q > 0xFFFF) { cv = 1; return; } D(R) = e << 16 | q; nz(q, 2); }
                return;
            }
            if ((op & 0x100) && m <= 1) {
                if (and && sz == 1) { u32 *a = m ? &A(R) : &D(R), *b = m ? &A(r) : &D(r), t = *a; *a = *b; *b = t; return; }
                if (and && sz == 2) { u32 t = D(R); D(R) = A(r); A(r) = t; return; }
                if (sz == 0) {      /* abcd, sbcd */
                    u32 a, b, ad = 0;
                    if (m) { A(r) -= 1; b = r8(A(r)); A(R) -= 1; ad = A(R); a = r8(ad); } else { b = D(r) & 255; a = D(R) & 255; }
                    s32 lo, v;
                    if (and) { lo = (a & 15) + (b & 15) + cx; v = (a & 0xF0) + (b & 0xF0) + (lo > 9 ? lo + 6 : lo); cc = cx = v > 0x99; if (cc) v += 0x60; }
                    else { lo = (s32)(a & 15) - (s32)(b & 15) - (s32)cx; v = (s32)(a & 0xF0) - (s32)(b & 0xF0) + (lo < 0 ? lo - 6 : lo); cc = cx = v < 0; if (cc) v -= 0x60; }
                    v &= 255; if (v) cz = 1;
                    if (m) w8(ad, v); else setd(R, v, 1);
                    return;
                }
                break;
            }
            if (op & 0x100) { u32 o = D(R); if (and) RMW((nz(v & o, s), v & o)); else RMW((nz(v | o, s), v | o)); }
            else { u32 v = get(m, r, s); v = and ? v & D(R) : v | D(R); nz(v, s); setd(R, v, s); }
            return;
        }
        case 9: case 13: {
            int ad = (op >> 12) == 13;
            if (sz == 3) { s = (op & 0x100) ? 4 : 2; u32 v = sx(get(m, r, s), s); A(R) += ad ? v : 0 - v; return; }
            if ((op & 0x100) && m <= 1) {
                u32 oz = cz, v;
                if (m == 0) { v = ad ? add(D(r), D(R), s, cx) : sub(D(r), D(R), s, cx); setd(R, v, s); }
                else { A(r) -= s; u32 b = rd(A(r), s); A(R) -= s; v = ad ? add(b, rd(A(R), s), s, cx) : sub(b, rd(A(R), s), s, cx); wr(A(R), v, s); }
                cz = v | oz; return;
            }
            if (op & 0x100) { u32 o = D(R); if (ad) RMW((cz = add(o, v, s, 0))); else RMW((cz = sub(o, v, s, 0))); }
            else { u32 v = get(m, r, s); v = ad ? add(v, D(R), s, 0) : sub(v, D(R), s, 0); cz = v; setd(R, v, s); }
            return;
        }
        case 11:
            if (sz == 3) { s = (op & 0x100) ? 4 : 2; cmp(sx(get(m, r, s), s), A(R), 4); return; }
            if (op & 0x100) {
                if (m == 1) { int st = (s == 1 && r == 7) ? 2 : s; u32 b = rd(A(r), s); A(r) += st; u32 a = rd(A(R), s); A(R) += (s == 1 && R == 7) ? 2 : s; cmp(b, a, s); return; }
                u32 o = D(R); RMW((nz(v ^ o, s), v ^ o)); return;
            }
            cmp(get(m, r, s), D(R), s); return;
        case 14:
            if (sz == 3) {
                u32 a = ea(m, r, 2), v = r16(a); int t = R, l = op >> 8 & 1; u32 sv = D(0);
                D(0) = v; shift(t, l, 1, 0, 2); v = D(0) & 0xFFFF; D(0) = sv; w16(a, v); return;
            }
            { u32 n = (op & 0x20) ? D(R) & 63 : (u32)(R ? R : 8); shift(op >> 3 & 3, op >> 8 & 1, n, r, s); return; }
    }
    dead = 1; dead_pc = at; dead_op = op;
}

void arc_init(const u8 *rom) {
    memset(mem, 0, sizeof mem); memcpy(mem, rom, 0x100000);
    memset(inputs, 0xFF, sizeof inputs); memset(d, 0, sizeof d);
    sr_hi = 0x2700; A(7) = r32(0); pc = r32(4); dead = stopped = 0; irq_pend = 0;
}
void arc_run(int n) {
    while (n-- > 0 && !dead) {
        if (irq_pend > (sr_hi >> 8 & 7)) {
            u32 l = irq_pend; irq_pend = 0; stopped = 0; except(24 + l); sr_hi = (sr_hi & ~0x700) | l << 8;
        }
        if (stopped) return;
        step();
    }
}
void arc_irq(int l) { irq_pend = l; }
/* a subroutine by itself, on a stack of its own; returns 0 when it came back */
int arc_call(u32 a, int limit) {
    u32 sv[16], sp = pc, ss = get_sr(); (void)sv;
    A(7) -= 4; w32(A(7), 0xFFFFFE); u32 top = A(7) + 4; pc = a;
    while (limit-- > 0 && !dead && !(pc == 0xFFFFFE && A(7) == top)) step();
    int bad = dead || limit <= 0; pc = sp; set_sr(ss);
    return bad;
}
u8 *arc_mem(void) { return mem; }
u32 *arc_regs(void) { return d; }
u8 *arc_inputs(void) { return inputs; }
u32 arc_info(int k) { return k == 0 ? pc : k == 1 ? (u32)dead : k == 2 ? dead_pc : k == 3 ? dead_op : k == 4 ? (u32)stopped : k == 5 ? watch_hits : k == 6 ? get_sr() : k == 7 ? watch_at : hist[(hp - 1 - (k - 10)) & 63]; }
void arc_setpc(u32 p) { pc = p; }
void arc_watch(u32 p) { watch_pc = p; watch_hits = 0; }
/* who writes this value here first? then arc_info(7) */
void arc_watch_mem(u32 a, u32 v) { watch_mem = a; watch_val = v; watch_hits = 0; watch_at = 0; }
int arc_sound(u16 *out) { int n = snd_n; memcpy(out, snd_q, n * 2); snd_n = 0; return n; }
