/* Turns the YM2151 part of a soundlog recording into sound: the arcade's lasers and mutant powers are played by that chip, and the
 * port plays them as samples (the Genesis's own FM voices are busy with the music).
 *   ym2151 <recording> <from second> <seconds> <out>      out: 16 bit mono, 62500 a second */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;

typedef struct { u32 ph; int env, st, key; } Op;        /* st: 0 attack, 1 decay, 2 sustain, 3 release */
enum { M1, M2, C1, C2 };                                /* the order of the registers */
static Op op[8][4];
static u8 r[256];
static int fb[8][2];
static u16 lsin[256], ex[256];
static u32 cnt, lfsr = 1, nph, lfo;
static int nbit, pmd, amd;

static void init(void) {
    for (int i = 0; i < 256; i++) {
        lsin[i] = (u16)lround(-log2(sin((2 * i + 1) * 3.14159265358979 / 1024)) * 256);
        ex[i] = (u16)lround(pow(2, 1 - (i + 1) / 256.0) * 1024);
    }
    for (int c = 0; c < 8; c++) for (int o = 0; o < 4; o++) { op[c][o].env = 1023; op[c][o].st = 3; }
}

static int out(int phase, int att) {
    int i = phase & 255;
    if (phase & 256) i ^= 255;
    int a = lsin[i] + (att << 2);
    int v = (a >> 8) > 12 ? 0 : ((ex[a & 255] << 2) >> (a >> 8));       /* 13 bits and sign */
    return phase & 512 ? -v : v;
}

/* the step patterns common to Yamaha's envelopes */
static int inc(int rate, u32 n) {
    static const u8 P[4] = { 0x00, 0x88, 0xAA, 0xEE }, Q[4] = { 0xAA, 0xBA, 0xEE, 0xFE };
    if (rate < 2) return 0;
    if (rate >= 60) return 8;
    if (rate >= 48) return (1 << ((rate >> 2) - 12)) << (P[rate & 3] >> (n & 7) & 1);
    int s = 11 - (rate >> 2);
    if (n & ((1u << s) - 1)) return 0;
    return Q[rate & 3] >> ((n >> s) & 7) & 1;
}

static int keyscale(int c, int k) { return (r[0x28 + c] & 127) >> 2 >> (3 - (r[0x80 + k] >> 6)); }

static void key(int c, int o, int on) {
    Op *p = &op[c][o];
    if (on && !p->key) {
        int k = o * 8 + c, ar = r[0x80 + k] & 31;
        p->ph = 0; p->st = 0;
        if (ar && 2 * ar + keyscale(c, k) >= 62) p->env = 0;
    }
    if (!on && p->key) p->st = 3;
    p->key = on;
}

static void wr(u8 a, u8 v) {
    static const u8 B[4] = { 8, 32, 16, 64 };
    if (a == 8) { for (int o = 0; o < 4; o++) key(v & 7, o, (v & B[o]) != 0); return; }
    if (a == 0x19) { if (v & 128) pmd = v & 127; else amd = v & 127; return; }
    r[a] = v;
}

static void envelopes(u32 n) {
    for (int c = 0; c < 8; c++) for (int o = 0; o < 4; o++) {
        Op *p = &op[c][o];
        int k = o * 8 + c, sl = r[0xE0 + k] >> 4;
        sl = (sl == 15 ? 31 : sl) << 5;
        if (p->st == 0 && p->env == 0) p->st = 1;
        if (p->st == 1 && p->env >= sl) p->st = 2;
        int b = p->st == 0 ? 2 * (r[0x80 + k] & 31) : p->st == 1 ? 2 * (r[0xA0 + k] & 31) : p->st == 2 ? 2 * (r[0xC0 + k] & 31)
                                                                                         : 4 * (r[0xE0 + k] & 15) + 2;
        int rate = b ? b + keyscale(c, k) : 0;
        if (rate > 63) rate = 63;
        int i = inc(rate, n);
        if (p->st == 0) { p->env = rate >= 62 ? 0 : p->env + ((~p->env * i) >> 4); if (p->env < 0) p->env = 0; }
        else { p->env += i; if (p->env > 1023) p->env = 1023; }
    }
}

static int sample(void) {
    static const double DT2[4] = { 0, 600, 781, 950 };
    static const int PMS[8] = { 0, 5, 10, 20, 50, 100, 400, 700 };
    static const u8 DT1[32][3] = {
        {0,1,2}, {0,1,2}, {0,1,2}, {0,1,2}, {1,2,2}, {1,2,3}, {1,2,3}, {1,2,3}, {1,2,4}, {1,3,4}, {1,3,4}, {1,3,5},
        {2,4,5}, {2,4,6}, {2,4,6}, {2,5,7}, {2,5,8}, {3,6,8}, {3,6,9}, {3,7,10}, {4,8,11}, {4,8,12}, {4,9,13}, {5,10,14},
        {5,11,16}, {6,12,17}, {6,13,19}, {7,14,20}, {8,16,22}, {8,16,22}, {8,16,22}, {8,16,22} };
    if (++cnt % 3 == 0) envelopes(cnt / 3);
    if (++nph >= (u32)(32 - (r[0x0F] & 31))) { nph = 0; nbit = lfsr & 1; lfsr = lfsr >> 1 | ((lfsr ^ lfsr >> 3) & 1) << 16; }
    lfo += (u32)((16 + (r[0x18] & 15)) << (r[0x18] >> 4));
    int l = lfo >> 22 & 255, am, pm;                    /* am 0..255, pm -128..127 */
    switch (r[0x1B] & 3) {
        case 0:  am = 255 - l; pm = l < 128 ? l : l - 256; break;
        case 1:  am = l < 128 ? 255 : 0; pm = l < 128 ? 127 : -128; break;
        case 2:  am = l < 128 ? 255 - l * 2 : l * 2 - 256; pm = l < 64 ? l * 2 : l < 192 ? 255 - l * 2 : l * 2 - 512; break;
        default: am = (int)(lfsr & 255); pm = am - 128;
    }
    int mix = 0;
    for (int c = 0; c < 8; c++) {
        int kc = r[0x28 + c] & 127, note = (kc & 15) - ((kc & 15) >> 2);
        int con = r[0x20 + c] & 7, f = r[0x20 + c] >> 3 & 7, pms = r[0x38 + c] >> 4 & 7, ams = r[0x38 + c] & 3;
        double cents = ((kc >> 4) * 12 + note - 56) * 100 + (r[0x30 + c] >> 2) / 64.0 * 100 + PMS[pms] * (pm / 128.0) * (pmd / 127.0);
        int e[4], x[4], ph[4], y, amt = ams ? (am * amd / 127) << (ams - 1) : 0;
        for (int o = 0; o < 4; o++) {
            static double lc[8][4]; static u32 ls[8][4];
            Op *p = &op[c][o];
            int k = o * 8 + c, d = r[0x40 + k] >> 4 & 7, m = r[0x40 + k] & 15;
            double cc = cents + DT2[r[0xC0 + k] >> 6];
            if (lc[c][o] != cc || !ls[c][o]) { lc[c][o] = cc; ls[c][o] = (u32)(440 * pow(2, cc / 1200) / 55930.4 * 1048576); }
            int s = (int)ls[c][o];
            if (d & 3) s += (d & 4 ? -1 : 1) * DT1[kc >> 2][(d & 3) - 1];
            p->ph = (p->ph + (u32)(m ? s * m : s / 2)) & 0xFFFFF;
            ph[o] = p->ph >> 10;
            e[o] = p->env + ((r[0x60 + k] & 127) << 3) + (r[0xA0 + k] & 128 ? amt : 0);
            if (e[o] > 1023) e[o] = 1023;
        }
        if (e[0] + e[1] + e[2] + e[3] == 4092) { fb[c][0] = fb[c][1] = 0; continue; }
        x[M1] = out(ph[M1] + (f ? (fb[c][0] + fb[c][1]) >> (10 - f) : 0), e[M1]);
        fb[c][1] = fb[c][0]; fb[c][0] = x[M1];
        int noise = c == 7 && (r[0x0F] & 128);          /* the last operator of the last voice can be noise */
#define O(i, m) (x[i] = out(ph[i] + ((m) >> 1), e[i]))
#define LAST(m) (noise ? (nbit ? 1 : -1) * ((e[C2] ^ 1023) << 1) : O(C2, m))
        switch (con) {
            case 0:  O(C1, x[M1]); O(M2, x[C1]); y = LAST(x[M2]); break;
            case 1:  O(C1, 0); O(M2, x[M1] + x[C1]); y = LAST(x[M2]); break;
            case 2:  O(C1, 0); O(M2, x[C1]); y = LAST(x[M1] + x[M2]); break;
            case 3:  O(C1, x[M1]); O(M2, 0); y = LAST(x[C1] + x[M2]); break;
            case 4:  O(C1, x[M1]); O(M2, 0); y = x[C1] + LAST(x[M2]); break;
            case 5:  O(C1, x[M1]); O(M2, x[M1]); y = x[C1] + x[M2] + LAST(x[M1]); break;
            case 6:  O(C1, x[M1]); O(M2, 0); y = x[C1] + x[M2] + LAST(0); break;
            default: O(C1, 0); O(M2, 0); y = x[M1] + x[C1] + x[M2] + LAST(0);
        }
        if (r[0x20 + c] & 0xC0) mix += y;
    }
    mix >>= 2;
    return mix > 32767 ? 32767 : mix < -32768 ? -32768 : mix;
}

int main(int n, char **v) {
    if (n < 5) return 1;
    FILE *f = fopen(v[1], "rb"), *o = fopen(v[4], "wb");
    if (!f || !o) return 1;
    double from = atof(v[2]) * 62500, to = from + atof(v[3]) * 62500, t = 0;
    u8 b[8];
    init();
    for (int more = 1; more && t < to;) {
        more = fread(b, 1, 8, f) == 8;
        double at = more ? (b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24) * (62500 / 16000.0) : to;
        for (; t < at && t < to; t++) { int16_t s = (int16_t)sample(); if (t >= from) fwrite(&s, 2, 1, o); }
        if (more && b[4] == 1) fseek(f, 16, SEEK_CUR);
        if (more && b[4] == 0) wr(b[5], b[6]);
    }
    return fclose(o);
}
