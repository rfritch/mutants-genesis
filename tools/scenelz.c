/* Packs the frames of a scene for md/scene.c.
 * Each frame is unpacked into a ring of work RAM; a match points at a place in that ring, whatever lies there at the time: older
 * frames, or the beginning of the same one. A frame never runs over the end of the ring: then it starts again at 0.
 * Packed frame: place in the ring, then { literal words << 8 | matching words, the literals, place of the match (if any) } ... 0. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint16_t ram[65536];

/* how long the words at `s` go on like d[0..]; the frame being written starts copying at ring place `at` */
static int same(const uint16_t *d, int n, int s, int at, int ring) {
    int k = 0;
    while (k < n && s + k < ring) {
        uint16_t v = (s < at && s + k >= at) ? d[s + k - at] : ram[s + k];
        if (v != d[k]) break;
        k++;
    }
    return k;
}

static int find(const uint16_t *d, int n, int at, int ring, int *where) {
    int best = 0;
    if (n > 255) n = 255;
    for (int q = 0; q < ring; q++) {            /* the ring is small: look everywhere */
        if (ram[q] != d[0] && q != at) continue;
        int k = same(d, n, q, at, ring);
        if (k > best) { best = k; *where = q; if (k >= n) break; }
    }
    return best;
}

int lz_pack(const uint16_t *in, const int *len, int frames, int ring, uint16_t *out) {
    int o = 0, pos = 0;
    memset(ram, 0, sizeof ram);
    for (int f = 0; f < frames; in += len[f], pos += len[f], f++) {
        int n = len[f], i = 0, lit = 0;
        if (pos + n > ring) pos = 0;
        out[o++] = (uint16_t)pos;
        while (i < n || lit) {
            int m = 0, s = 0;
            if (i < n) {
                m = find(in + i, n - i, pos + i, ring, &s);
                if (m >= 2 && m < 40 && i + 1 < n) {    /* would the next word start a longer one? */
                    uint16_t keep = ram[pos + i]; int s2 = 0;
                    ram[pos + i] = in[i];
                    if (find(in + i + 1, n - i - 1, pos + i + 1, ring, &s2) > m + 1) m = 0;
                    ram[pos + i] = keep;
                }
                if (m == 2 && lit) m = 0;
                if (m < 2) { ram[pos + i] = in[i]; i++; lit++; m = 0; if (lit < 255 && i < n) continue; }
            }
            out[o++] = (uint16_t)(lit << 8 | m);
            memcpy(out + o, in + i - lit, lit * 2); o += lit; lit = 0;
            if (m) { out[o++] = (uint16_t)s; memcpy(ram + pos + i, in + i, m * 2); i += m; }
        }
        out[o++] = 0;
    }
    return o;
}
