/* Everything on screen. The next picture is built in RAM (render_prepare) together with a list of DMA transfers;
 * render_commit sends that list in the vertical blank. A sprite's pieces and its tiles always go out in the same
 * blank, so a picture never appears with the tiles of another one. */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

/* ------------------------------------------------------------------ DMA list */
typedef struct { uint16_t inc, len_l, len_h, src_l, src_m, src_h, cmd1, cmd2; } DmaCmd;

#define DMA_MAX 96
static DmaCmd  dmaq[DMA_MAX];
static uint8_t dma_n;
static int16_t budget;      /* bytes that still fit in the coming blank */
#define BLANK_BYTES 5900    /* 38 lines of 205 bytes, less interrupt, list handling and a margin */
#define CMD_COST    64

static void dma_put(uint32_t src, uint16_t dst, uint16_t words, uint8_t inc, uint8_t cram) {
    while (words && dma_n < DMA_MAX) {
        uint32_t room = (0x20000UL - (src & 0x1FFFFUL)) >> 1;   /* a transfer can't cross a 128 KB line */
        uint16_t n = (room < words) ? (uint16_t)room : words;
        uint32_t s = src >> 1;
        DmaCmd *d = &dmaq[dma_n++];
        d->inc = (uint16_t)(0x8F00 | inc);
        d->len_l = (uint16_t)(0x9300 | (n & 0xFF));
        d->len_h = (uint16_t)(0x9400 | (n >> 8));
        d->src_l = (uint16_t)(0x9500 | (s & 0xFF));
        d->src_m = (uint16_t)(0x9600 | ((s >> 8) & 0xFF));
        d->src_h = (uint16_t)(0x9700 | ((s >> 16) & 0x7F));
        d->cmd1 = (uint16_t)((cram ? 0xC000 : 0x4000) | (dst & 0x3FFF));
        d->cmd2 = (uint16_t)(0x0080 | (dst >> 14));
        budget -= (int16_t)(n * 2 + CMD_COST);
        src += (uint32_t)n << 1;
        dst += (uint16_t)(n * inc);
        words -= n;
    }
}

/* ------------------------------------------------------------------ colours and fades */
static uint16_t pal_want[64], pal_out[64], hud_want[16];
static uint8_t  fade_level = 8, fade_wait, pal_dirty, flash;
static int8_t   fade_dir;

static const uint16_t HUD_PAL0[16] = {
    0x0420, 0x0000, 0x008E, 0x0EEE, 0x0420, 0x0864, 0x00C2, 0x08EE,
    0x002E, 0x028E, 0x0EE4, 0x0E60, 0x00EE, 0x024E, 0x0ECE, 0x0000
};

static uint16_t dim(uint16_t c) {
    uint16_t l = fade_level;
    if (l >= 8) return c;
    return (uint16_t)((((c & 0x00E) * l >> 3) & 0x00E) | (((c & 0x0E0) * l >> 3) & 0x0E0) |
                      ((((c >> 4) & 0x0E0) * l >> 3 & 0x0E0) << 4));
}

static uint16_t lift(uint16_t c) {
    uint16_t add = (uint16_t)(flash >> 1), r = (c >> 1) & 7, g = (c >> 5) & 7, b = (c >> 9) & 7;
    r += add; g += add; b += add;
    if (r > 7) r = 7;
    if (g > 7) g = 7;
    if (b > 7) b = 7;
    return (uint16_t)(b << 9 | g << 5 | r << 1);
}

static void set_line(int line, const uint16_t *c) {
    for (int i = 0; i < 16; i++) pal_want[line * 16 + i] = c[i];
    pal_dirty = 1;
}

static void colours_update(void) {
    if (fade_dir && ++fade_wait >= 2) {
        fade_wait = 0;
        fade_level = (uint8_t)(fade_level + fade_dir);
        if (fade_level == 0 || fade_level >= 8) fade_dir = 0;
        pal_dirty = 1;
    }
    if (flash) { flash--; pal_dirty = 1; }
    if (!pal_dirty) return;
    pal_dirty = 0;
    for (int i = 0; i < 64; i++) pal_out[i] = dim((flash && i < 32) ? lift(pal_want[i]) : pal_want[i]);
    if (hud_split_enabled == 1) {
        for (int i = 0; i < 16; i++) { pal0_bg_cram[i] = pal_out[i]; pal0_hud_cram[i] = dim(hud_want[i]); }
        dma_put((uint32_t)(pal_out + 16), 32, 48, 2, 1);
    } else {
        dma_put((uint32_t)pal_out, 0, 64, 2, 1);
    }
}

void render_fade(int8_t dir) { fade_dir = dir; fade_wait = 0; }

/* ------------------------------------------------------------------ text plane (menus) / status bar */
static uint16_t scr[28][40];
static uint32_t scr_dirty;
static uint16_t scr_plane;

static inline void scr_put(int x, int y, uint16_t w) {
    if (scr[y][x] != w) { scr[y][x] = w; scr_dirty |= 1UL << y; }
}

static inline uint16_t hud_tile(uint16_t t) { return (uint16_t)(0x8000 | (TILE_HUD_BASE + t)); }

void render_text(int x, int y, const char *s) {
    for (; *s && x < 40; x++) {
        char c = *s++;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c < 32 || c > 95) c = 32;
        scr_put(x, y, hud_tile((uint16_t)(c - 32)));
    }
}

void hud_text(int x, int y, const char *s) { render_text(x, y, s); }

void render_num(int x, int y, uint32_t v, int digits) {
    for (int i = digits - 1; i >= 0; i--) {
        uint32_t q = v / 10;
        scr_put(x + i, y, hud_tile((uint16_t)(16 + (v - q * 10))));
        v = q;
    }
}

static void scr_fill(uint16_t w) {
    for (int y = 0; y < 28; y++) for (int x = 0; x < 40; x++) scr[y][x] = w;
    scr_dirty = 0x0FFFFFFFUL;
}

static void scr_block(int x, int y, int w, int h, uint16_t first) {
    for (int r = 0; r < h; r++) for (int c = 0; c < w; c++) scr_put(x + c, y + r, first++);
}

static void scr_send(void) {
    for (int y = 0; y < 28 && scr_dirty; y++) {
        if (!(scr_dirty & (1UL << y))) continue;
        if (budget < 80 + CMD_COST) break;
        dma_put((uint32_t)scr[y], (uint16_t)(scr_plane + y * 128), 40, 2, 0);
        scr_dirty &= ~(1UL << y);
    }
}

/* ------------------------------------------------------------------ sprite slots */
static const uint16_t SLOT_TILE[NUM_VRAM_SLOTS] = {
    TILE_SPR_BASE, TILE_SPR_BASE + 78,                                               /* players, 78 tiles */
    TILE_SPR_BASE + 156, TILE_SPR_BASE + 233, TILE_SPR_BASE + 310, TILE_SPR_BASE + 387, /* soldiers, 77 */
    TILE_SPR_BASE + 310,                                                             /* boss, 154: over soldiers 2 and 3 */
    TILE_FX0, TILE_FX1                                                               /* 112 and 64 */
};

#define NO_FID 0xFFFF
typedef struct {
    uint32_t tile_off;      /* what is in video memory */
    uint16_t fid;           /* the frame to draw; NO_FID = nothing usable loaded */
    uint8_t  remap;
    uint32_t job_off;       /* being unpacked or getting player 2's colours */
    uint16_t job_done;      /* tiles */
    const uint8_t *job_rows;
} Slot;
static Slot slots[NUM_VRAM_SLOTS];
static uint8_t slot_buf[(78 + 78 + 154 + 112) * 32] __attribute__((aligned(4)));    /* pictures being unpacked: players, boss, power */
static uint8_t common_fx[16384] __attribute__((aligned(4)));                /* shots and explosions in the colours of now; scenes are unpacked here */
static uint8_t scene_on;                /* a scene has the screen, or its last picture */
static void scene_pens(const uint16_t *want, uint8_t *pen);
static uint16_t common_done;

static uint8_t *slot_room(int s) { return slot_buf + (uint16_t)(s == SLOT_P1 ? 0 : s == SLOT_P2 ? 78 : s == SLOT_FX0 ? 310 : 156) * 32; }

/* Colours are changed by a table for two pixels at once; it is made of the 16 pens that build.py stores */
typedef struct { uint8_t which, lut[256]; } Lut;
static Lut lut_p2, lut_fx, lut_fire;
static const uint8_t *lut_get(Lut *l, uint8_t n) {      /* n: 0 effects, 1 fire, 2.. heroes */
    uint8_t which = (uint8_t)(scene_on ? 200 + n : g_game.cast * 8 + n + 1), own[16];
    if (l->which != which) {
        const uint8_t *pen = (const uint8_t *)CAST_PENS_ADDR + ((uint16_t)(g_game.cast * 8 + n) << 4);
        uint8_t *o = l->lut;
        if (scene_on) { scene_pens(HERO_PALS_MD[n - 2], own); pen = own; }
        for (int i = 0; i < 16; i++) {
            uint8_t hi = (uint8_t)(pen[i] << 4);
            for (int j = 0; j < 16; j++) *o++ = hi | pen[j];
        }
        l->which = which;
    }
    return l->lut;
}

void render_slot_clear(int s) {
    slots[s].tile_off = 0xFFFFFFFFUL; slots[s].job_off = 0xFFFFFFFFUL; slots[s].fid = NO_FID; slots[s].remap = 255;
}

/* bytes (a multiple of 32) through a 256-entry table */
static void remap_bytes(const uint8_t *src, uint8_t *dst, const uint8_t *lut, uint16_t n) {
    uint16_t loops = (uint16_t)(n / 8 - 1);
    __asm__ volatile(
        "moveq #0,%%d0\n"
        "1:\n"
        ".rept 8\n"
        "move.b (%0)+,%%d0\n"
        "move.b (%2,%%d0.w),(%1)+\n"
        ".endr\n"
        "dbra %3,1b\n"
        : "+a"(src), "+a"(dst), "+a"(lut), "+d"(loops) : : "d0", "cc", "memory");
}

/* tiles stored as a byte that tells which rows hold anything, and those rows */
static const uint8_t *unpack(const uint8_t *mask, const uint8_t *rows, uint8_t *dst, uint16_t tiles) {
    uint16_t n = (uint16_t)(tiles - 1);
    __asm__ volatile(
        "moveq #0,%%d1\n"
        "1: move.b (%0)+,%%d0\n"
        "cmp.b #0xFF,%%d0\n"
        "bne.s 2f\n"
        ".rept 8\n"
        "move.l (%1)+,(%2)+\n"
        ".endr\n"
        "dbra %3,1b\n"
        "bra.s 9f\n"
        "2:\n"
        ".rept 8\n"
        "add.b %%d0,%%d0\n"
        "bcc.s 3f\n"
        "move.l (%1)+,(%2)+\n"
        "bra.s 4f\n"
        "3: move.l %%d1,(%2)+\n"
        "4:\n"
        ".endr\n"
        "dbra %3,1b\n"
        "9:\n"
        : "+a"(mask), "+a"(rows), "+a"(dst), "+d"(n) : : "d0", "d1", "cc", "memory");
    return rows;
}

#define REMAP_STEP 40           /* tiles per frame, so the conversion never takes more than a quarter of it */
#define UNPACK_STEP 80
#define BOTH_STEP 32

/* the common effects follow the colours of whoever is on screen, a few tiles at a time */
static void common_step(uint16_t tiles) {
    while (tiles && common_done < COMMON_FX_LEN) {
        uint16_t end = common_done < FIRE_FROM ? FIRE_FROM : COMMON_FX_LEN, n = (uint16_t)(end - common_done);
        const uint8_t *lut = common_done < FIRE_FROM ? lut_get(&lut_fx, 0) : lut_get(&lut_fire, 1);
        if (n > tiles * 32) n = (uint16_t)(tiles * 32);
        remap_bytes((const uint8_t *)COMMON_FX_ADDR + common_done, common_fx + common_done, lut, n);
        common_done += n;
        tiles -= n >> 5;
    }
}

static void slot_want(int s, uint16_t fid, uint8_t remap) {
    Slot *sl = &slots[s];
    const SprFrame *fr = &((const SprFrame *)SPR_FRAMES_ADDR)[fid];
    if (fr->n_tiles == 0 || (sl->tile_off == fr->tile_off && sl->remap == remap)) { sl->fid = fid; return; }
    uint16_t bytes = (uint16_t)fr->n_tiles * 32;
    uint32_t src = SPR_TILES_ADDR + fr->tile_off;
    if (fr->how == SPR_IN_RAM) {
        if (common_done < (uint16_t)fr->tile_off + bytes) return;
        src = (uint32_t)(common_fx + (uint16_t)fr->tile_off);
    } else if (remap < 6 || fr->how == SPR_PACKED) {
        uint8_t *buf = slot_room(s);
        if (sl->job_off != fr->tile_off) {
            sl->job_off = fr->tile_off; sl->job_done = 0;
            sl->job_rows = (const uint8_t *)src + ((fr->n_tiles + 1) & ~1);
        }
        if (sl->job_done < fr->n_tiles) {
            uint16_t n = fr->n_tiles - sl->job_done, max = remap >= 6 ? UNPACK_STEP : fr->how == SPR_PACKED ? BOTH_STEP : REMAP_STEP;
            uint8_t *to = buf + sl->job_done * 32;
            const uint8_t *from = (const uint8_t *)src + sl->job_done * 32;
            if (n > max) n = max;
            if (fr->how == SPR_PACKED) { sl->job_rows = unpack((const uint8_t *)src + sl->job_done, sl->job_rows, to, n); from = to; }
            if (remap < 6) remap_bytes(from, to, lut_get(&lut_p2, (uint8_t)(2 + remap)), n * 32);
            sl->job_done += n;
            if (sl->job_done < fr->n_tiles) return;
        }
        src = (uint32_t)buf;
    }
    if (budget < (int16_t)(bytes + CMD_COST * 2) || dma_n > DMA_MAX - 3) return;     /* next time */
    dma_put(src, (uint16_t)(SLOT_TILE[s] * 32), bytes >> 1, 2, 0);
    sl->tile_off = fr->tile_off; sl->remap = remap; sl->fid = fid; sl->job_off = 0xFFFFFFFFUL;
}

/* ------------------------------------------------------------------ sprite list */
typedef struct { uint16_t y, size_link, attr, x; } SatEntry;
static SatEntry sat_buf[80] __attribute__((aligned(4)));
static uint8_t  sat_count;

static inline void sat_push(int16_t sx, int16_t sy, uint8_t size, uint16_t attr) {
    if (sat_count >= 80 || sx <= -32 || sx >= 320 || sy <= -32 || sy >= 224) return;
    SatEntry *e = &sat_buf[sat_count++];
    e->y = (uint16_t)(sy + 128);
    e->size_link = (uint16_t)((uint16_t)size << 8 | sat_count);
    e->attr = attr;
    e->x = (uint16_t)(sx + 128);
}

static void sat_picture(int s, int16_t sx, int16_t sy, uint8_t flip, uint8_t pal) {
    uint16_t fid = slots[s].fid;
    if (fid == NO_FID) return;
    const SprFrame *fr = &((const SprFrame *)SPR_FRAMES_ADDR)[fid];
    const SprPiece *p = &((const SprPiece *)SPR_PIECES_ADDR)[fr->piece_off];
    uint16_t base = (uint16_t)(TILE_ATTR(pal, 1, 0, 0, 0) + SLOT_TILE[s]);
    for (uint8_t n = fr->n_pieces; n; n--, p++) {
        uint8_t sz = p->size_bits;
        uint16_t attr = (uint16_t)((base + p->tile_off) ^ ((sz & 0x30) << 7));
        if (flip) sat_push((int16_t)(sx - p->dx - (((sz >> 2) & 3) + 1) * 8), sy + p->dy, sz & 15, attr ^ 0x0800);
        else      sat_push(sx + p->dx, sy + p->dy, sz & 15, attr);
    }
}

static void sat_finish(void) {
    if (sat_count == 0) {
        sat_buf[0].y = sat_buf[0].size_link = sat_buf[0].attr = sat_buf[0].x = 0;
        sat_count = 1;
    }
    sat_buf[sat_count - 1].size_link &= 0xFF00;
    dma_put((uint32_t)sat_buf, VRAM_SAT, (uint16_t)(sat_count * 4), 2, 0);
}

/* ------------------------------------------------------------------ stage: tiles and columns stream in ahead of the camera */
typedef struct { uint16_t slot, count, src; } TileRun;
static const uint16_t *st_first, *st_map_a, *st_map_b;
static const TileRun  *st_runs;
static uint32_t st_tiles;
static uint16_t st_wa, st_wb, st_steps, st_run, st_part;
static int16_t  st_col_a, st_col_b;     /* next column to draw */

/* The row below the picture mirrors the last one, so that nothing black shows when the ground shakes */
static uint16_t edge[2][64];
static uint32_t edge_word(int plane, const uint16_t *map, int16_t col) {
    uint16_t *e = &edge[plane][col & 63];
    *e = map[(uint32_t)col * 24 + 23] ^ 0x1000;
    return (uint32_t)e;
}

static void stage_stream(void) {
    int k = g_game.cam_x >> 3;
    if (k > (int)st_steps) k = st_steps;
    uint16_t end = st_first[k + 1];
    int16_t room = 32 * 32;
    while (st_run < end && room > 0) {
        const TileRun *r = &st_runs[st_run];
        uint16_t n = r->count - st_part;
        if ((int16_t)(n * 32) > room) n = (uint16_t)(room >> 5);
        dma_put(st_tiles + ((uint32_t)(r->src + st_part) << 5), (uint16_t)((r->slot + st_part) << 5), n * 16, 2, 0);
        room -= (int16_t)(n * 32 + CMD_COST);
        st_part += n;
        if (st_part >= r->count) { st_part = 0; st_run++; }
    }
    while (st_col_a <= k + 42 && st_col_a < (int)st_wa) {
        dma_put((uint32_t)(st_map_a + (uint32_t)st_col_a * 24), (uint16_t)(VRAM_PLANE_A + 4 * 128 + (st_col_a & 63) * 2), 24, 128, 0);
        dma_put(edge_word(0, st_map_a, st_col_a), (uint16_t)(VRAM_PLANE_A + 28 * 128 + (st_col_a & 63) * 2), 1, 2, 0);
        st_col_a++;
    }
    int kb = g_game.cam_x >> 4;
    while (st_col_b <= kb + 42 && st_col_b < (int)st_wb) {
        dma_put((uint32_t)(st_map_b + (uint32_t)st_col_b * 24), (uint16_t)(VRAM_PLANE_B + 4 * 128 + (st_col_b & 63) * 2), 24, 128, 0);
        dma_put(edge_word(1, st_map_b, st_col_b), (uint16_t)(VRAM_PLANE_B + 28 * 128 + (st_col_b & 63) * 2), 1, 2, 0);
        st_col_b++;
    }
}

/* ------------------------------------------------------------------ leaving and starting screens */
static void vdp_clear_plane(uint16_t plane, uint16_t w) {
    vdp_reg(15, 2);
    vdp_set_vram_write(plane);
    for (int i = 0; i < 64 * 32; i++) VDP_DATA = w;
}

static int16_t scroll_ax, scroll_bx, scroll_y;

/* the display goes off, black */
static void dark(void) {
    vdp_wait_vblank();
    vdp_reg(1, 0x34);
    vdp_set_hud_mode(0);
    vdp_set_cram_write(0);
    VDP_DATA = 0;
    z80_dma_flag(0);
}

static void screen_begin(void) {
    dark();
    __asm__ volatile("move #0x2700, %sr");
    vdp_reg(11, 0);
    scene_on = 0;
    dma_n = 0;
    sat_count = 0;
    fade_level = 0; fade_dir = 0; flash = 0;
    scroll_ax = scroll_bx = scroll_y = 0;
    vdp_dma_vram(HUD_TILES_ADDR, TILE_HUD_BASE * 32, HUD_TILES_LEN / 2);
    vdp_set_vram_write(0);
    for (int i = 0; i < 16; i++) VDP_DATA = 0;      /* tile 0 stays blank */
    vdp_clear_plane(VRAM_PLANE_A, 0x8000);
    vdp_clear_plane(VRAM_PLANE_B, 0x8000);
    for (int i = 0; i < NUM_VRAM_SLOTS; i++) render_slot_clear(i);
    for (int i = 0; i < 16; i++) hud_want[i] = HUD_PAL0[i];
    scr_plane = VRAM_PLANE_A;
    scr_fill(0x8000);
}

/* Everything drawn so far goes out at once (the display is off), then the picture fades in. */
static void screen_end(uint8_t split) {
    vdp_set_hud_mode(split);
    pal_dirty = 1;
    colours_update();       /* all black: the fade starts from there */
    vdp_set_cram_write(0);
    for (int i = 0; i < 64; i++) VDP_DATA = 0;
    sat_finish();
    dma_n = 0;
    for (int y = 0; y < 28; y++) vdp_dma_vram((uint32_t)scr[y], (uint16_t)(scr_plane + y * 128), 40);
    scr_dirty = 0;
    vdp_dma_vram((uint32_t)sat_buf, VRAM_SAT, (uint16_t)(sat_count * 4));
    vdp_set_scroll(scroll_ax, scroll_bx, 0, 0);
    vdp_reg(1, 0x74);
    render_fade(1);
    __asm__ volatile("move #0x2000, %sr");
}

/* ------------------------------------------------------------------ status bar */
static const char * const HERO_SHORT[6] = { "CYCLOPS  ", "COLOSSUS ", "WOLVERINE", "STORM    ", "N.CRAWLER", "DAZZLER  " };
static const char * const HERO_FULL[6] = { "CYCLOPS", "COLOSSUS", "WOLVERINE", "STORM", "NIGHTCRAWLER", "DAZZLER" };
static const char * const BOSS_NAMES[8] = {      /* EN_PYRO and up */
    "PYRO", "THE BLOB", "WENDIGO", "NIMROD", "WHITE QUEEN", "JUGGERNAUT", "MONOLITH", "MAGNETO"
};
static uint8_t hud_hero[2];
static uint8_t portrait_buf[512] __attribute__((aligned(4)));

static void hud_bar(int x, int y, int16_t v, int16_t max, int cells, uint16_t full, uint16_t half) {
    int seg = (v > 0) ? ((int32_t)v * cells * 2 + max - 1) / max : 0;
    for (int i = 0; i < cells; i++) scr_put(x + i, y, hud_tile(seg >= i * 2 + 2 ? full : (seg == i * 2 + 1 ? half : 65)));
}

static void hud_player(int i, int x) {
    Player *p = &g_players[i];
    uint8_t own = (i == 0 || p->hero_id == g_players[0].hero_id);
    if (hud_hero[i] != p->hero_id) {
        uint32_t src = PORTRAITS32_ADDR + (uint32_t)p->hero_id * 512;
        if (!own) {
            remap_bytes((const uint8_t *)src, portrait_buf, lut_get(&lut_p2, (uint8_t)(2 + p->hero_id)), 512);
            src = (uint32_t)portrait_buf;
        }
        dma_put(src, (uint16_t)((i ? TILE_P2_PORTRAIT : TILE_P1_PORTRAIT) * 32), 256, 2, 0);
        hud_hero[i] = p->hero_id;
    }
    scr_block(x, 0, 4, 4, TILE_ATTR(own ? 2 : 3, 1, 0, 0, i ? TILE_P2_PORTRAIT : TILE_P1_PORTRAIT));
    render_text(x + 4, 0, HERO_SHORT[p->hero_id]);
    hud_bar(x + 4, 1, p->hp, p->max_hp, 9, 66, 67);
    for (int k = 0; k < 9; k++) scr_put(x + 4 + k, 2, hud_tile(k < p->powers ? 69 : 64));
    render_num(x + 4, 3, p->score, 6);
    render_text(x + 10, 3, " L");
    render_num(x + 12, 3, p->lives, 1);
}

static void hud_out(int i, int x) {     /* a player who isn't playing */
    for (int r = 0; r < 4; r += 2) for (int c = 0; c < 13; c++) scr_put(x + c, r, hud_tile(64));
    uint8_t on = (g_game.frame & 32) != 0;
    render_text(x, 1, on ? (i ? "  2P  PRESS  " : "  1P  PRESS  ") : "             ");
    render_text(x, 3, on ? "    START    " : "             ");
    hud_hero[i] = 255;
}

static void render_hud(void) {
    for (int i = 0; i < 2; i++) {
        if (g_players[i].active) hud_player(i, i ? 27 : 0); else hud_out(i, i ? 27 : 0);
    }
    Enemy *boss = 0;
    for (int i = 0; i < MAX_ENEMIES; i++) if (g_enemies[i].active && g_enemies[i].is_boss) boss = &g_enemies[i];
    /* the middle: columns 13-26 */
    char line[16] = "              ";
    render_text(13, 0, line);
    if (g_game.mode == MODE_GAME_OVER) {
        render_text(13, 1, "  CONTINUE?   ");
        render_num(25, 1, g_game.continue_sec, 1);
        render_text(13, 2, line);
        render_text(13, 3, " PRESS  START ");
        return;
    }
    render_text(13, 3, line);
    if (g_game.pause)                        render_text(13, 1, "    PAUSE     ");
    else if (boss) {
        const char *n = BOSS_NAMES[boss->type - EN_PYRO];
        int len = 0; while (n[len]) len++;
        for (int k = 0; k < len; k++) line[(14 - len) / 2 + k] = n[k];
        render_text(13, 1, line);
    } else if (g_game.go_arrow_timer && (g_game.frame & 16)) {
        render_text(13, 1, "    GO!       ");
        scr_put(21, 1, hud_tile(70)); scr_put(22, 1, hud_tile(70)); scr_put(23, 1, hud_tile(71));
    } else {
        render_text(13, 1, "   STAGE      ");
        render_num(22, 1, g_game.stage + 1, 1);
    }
    if (boss) { render_text(13, 2, "  "); hud_bar(15, 2, boss->hp, boss->max_hp, 10, 68, 68); render_text(25, 2, "  "); }
    else render_text(13, 2, "              ");
}

/* ------------------------------------------------------------------ the game */
static uint8_t cast_new;
static uint32_t static_fx(void) { return STATIC_FX_ADDR + (uint32_t)CAST_GROUP[g_game.cast] * 43 * 32; }

void render_cast(uint8_t cast) {
    g_game.cast = cast;
    cast_new = 1;
    set_line(3, CAST_PAL3_MD[cast]);
    /* whatever is converted to these colours has to be converted again; until then the old picture stays */
    slots[SLOT_P2].tile_off = slots[SLOT_P2].job_off = 0xFFFFFFFFUL;
    render_slot_clear(SLOT_FX0); render_slot_clear(SLOT_FX1);
    common_done = 0;
    hud_hero[1] = 255;
}

void render_load_stage(uint8_t s) {
    const uint8_t *blob = (const uint8_t *)STAGE_ADDRS[s];
    const uint16_t *h = (const uint16_t *)(blob + 64);
    const uint32_t *off = (const uint32_t *)(blob + 72);
    screen_begin();
    st_wa = h[0]; st_wb = h[1]; st_steps = h[2];
    st_first = (const uint16_t *)(blob + off[0]);
    st_runs  = (const TileRun *)(blob + off[1]);
    st_map_a = (const uint16_t *)(blob + off[2]);
    st_map_b = (const uint16_t *)(blob + off[3]);
    st_tiles = STAGE_ADDRS[s] + off[4];
    g_game.stage_w_px = st_wa * 8;

    int k = g_game.cam_x >> 3;
    for (st_run = 0; st_run < st_first[k + 1]; st_run++) {
        const TileRun *r = &st_runs[st_run];
        vdp_dma_vram(st_tiles + ((uint32_t)r->src << 5), (uint16_t)(r->slot << 5), r->count * 16);
    }
    st_part = 0;
    for (st_col_a = k; st_col_a <= k + 42 && st_col_a < (int)st_wa; st_col_a++) {
        vdp_dma_vram_inc((uint32_t)(st_map_a + (uint32_t)st_col_a * 24), (uint16_t)(VRAM_PLANE_A + 4 * 128 + (st_col_a & 63) * 2), 24, 128);
        vdp_dma_vram(edge_word(0, st_map_a, st_col_a), (uint16_t)(VRAM_PLANE_A + 28 * 128 + (st_col_a & 63) * 2), 1);
    }
    k = g_game.cam_x >> 4;
    for (st_col_b = k; st_col_b <= k + 42 && st_col_b < (int)st_wb; st_col_b++) {
        vdp_dma_vram_inc((uint32_t)(st_map_b + (uint32_t)st_col_b * 24), (uint16_t)(VRAM_PLANE_B + 4 * 128 + (st_col_b & 63) * 2), 24, 128);
        vdp_dma_vram(edge_word(1, st_map_b, st_col_b), (uint16_t)(VRAM_PLANE_B + 28 * 128 + (st_col_b & 63) * 2), 1);
    }
    vdp_reg(15, 2);

    g_game.cast = (s == 7) ? (uint8_t)(3 + EN_MAGNETO) : STAGE_CAST[s];
    cast_new = 0;
    common_done = 0;
    common_step(COMMON_FX_LEN / 32);
    uint32_t fx = static_fx();
    vdp_dma_vram(fx, TILE_SPARKS * 32, 27 * 16);
    vdp_dma_vram(fx + 27 * 32, TILE_PILL * 32, 12 * 16);
    vdp_dma_vram(fx + 39 * 32, TILE_DOME * 32, 4 * 16);

    set_line(0, (const uint16_t *)blob);
    set_line(1, (const uint16_t *)(blob + 32));
    set_line(2, HERO_PALS_MD[g_players[0].hero_id]);
    set_line(3, CAST_PAL3_MD[g_game.cast]);
    scr_plane = VRAM_WINDOW;
    scr_fill(hud_tile(64));
    hud_hero[0] = hud_hero[1] = 255;
    scroll_ax = g_game.cam_x; scroll_bx = g_game.cam_x >> 1;
    screen_end(1);
    fade_level = 8; fade_dir = 0; pal_dirty = 1;        /* at once, as in the arcade */
}

typedef struct { int16_t y; uint8_t kind, idx; } DrawItem;

void render_prepare(void) {
    static uint8_t turn;
    budget = BLANK_BYTES - 700;                 /* the sprite list */
    dma_n = 0;
    if (g_game.flash_frames) { flash = g_game.flash_frames; g_game.flash_frames = 0; }
    colours_update();
    stage_stream();
    if (cast_new) {
        uint32_t fx = static_fx();
        dma_put(fx, TILE_SPARKS * 32, 27 * 16, 2, 0);
        dma_put(fx + 27 * 32, TILE_PILL * 32, 12 * 16, 2, 0);
        dma_put(fx + 39 * 32, TILE_DOME * 32, 4 * 16, 2, 0);
        cast_new = 0;
    }
    if (common_done < COMMON_FX_LEN) common_step(24);
    if ((g_game.frame & 3) == 0) render_hud();
    scr_send();

    /* Pictures wanted now. Whoever finds the blank full keeps the old picture for one more frame. */
    if (g_players[0].active) slot_want(SLOT_P1, g_players[0].cur_fid, 255);
    if (g_players[1].active) slot_want(SLOT_P2, g_players[1].cur_fid, g_players[1].hero_id == g_players[0].hero_id ? 255 : g_players[1].hero_id);
    FxObj *big = 0, *shot = 0;
    for (int i = 0; i < MAX_FX; i++) {
        FxObj *f = &g_fx[i];
        if (!f->active) continue;
        if (f->kind == FXK_POWER || (f->kind == FXK_EXPLODE && (!big || big->kind != FXK_POWER))) { if (!big || big->kind != f->kind) big = f; }
        else if (f->kind == FXK_SHOT && !shot) shot = f;
    }
    uint8_t big_pal = 3;
    if (big) {
        uint8_t re = 255;
        if (big->kind == FXK_POWER) {
            uint8_t h = g_players[big->owner].hero_id;
            if (big->owner == 0 || h == g_players[0].hero_id) big_pal = 2; else re = h;
        }
        slot_want(SLOT_FX0, big->cur_fid, re);
    }
    if (shot) slot_want(SLOT_FX1, shot->cur_fid, 255);
    if (++turn >= MAX_ENEMIES) turn = 0;
    for (int i = 0, e = turn; i < MAX_ENEMIES; i++) {
        if (g_enemies[e].active) slot_want(SLOT_EN0 + e, g_enemies[e].cur_fid, 255);
        if (++e >= MAX_ENEMIES) e = 0;
    }

    /* Nearest first */
    DrawItem items[MAX_PLAYERS + MAX_ENEMIES + MAX_FX];
    int n = 0;
    for (int i = 0; i < MAX_PLAYERS; i++) if (g_players[i].active) { items[n].y = g_players[i].y; items[n].kind = 0; items[n++].idx = (uint8_t)i; }
    for (int i = 0; i < MAX_ENEMIES; i++) if (g_enemies[i].active) { items[n].y = g_enemies[i].y; items[n].kind = 1; items[n++].idx = (uint8_t)i; }
    for (int i = 0; i < MAX_FX; i++) if (g_fx[i].active) {
        items[n].y = g_fx[i].y + ((g_fx[i].kind == FXK_ORB || g_fx[i].kind == FXK_HEALTH) ? 0 : 12);
        items[n].kind = 2; items[n++].idx = (uint8_t)i;
    }
    for (int i = 1; i < n; i++) {
        DrawItem key = items[i];
        int j = i - 1;
        while (j >= 0 && items[j].y < key.y) { items[j + 1] = items[j]; j--; }
        items[j + 1] = key;
    }

    sat_count = 0;
    const AnimDef *fxa = FX_ANIM_TABLE[g_game.cast];
    for (int i = 0; i < n; i++) {
        int k = items[i].idx;
        if (items[i].kind == 0) {
            Player *p = &g_players[k];
            if (p->invuln_timer && p->state != HANIM_POWER && p->state != HANIM_THROW && p->state != HANIM_KNOCKDOWN && (p->invuln_timer & 7) > 4) continue;
            uint8_t pal = (k == 0 || p->hero_id == g_players[0].hero_id) ? 2 : 3;
            sat_picture(SLOT_P1 + k, p->x - g_game.cam_x, p->y - p->z, p->facing_left, pal);
        } else if (items[i].kind == 1) {
            Enemy *e = &g_enemies[k];
            if ((e->flash_timer & 2) || (e->enter && e->enter < ENTER_SEEN)) continue;
            sat_picture(SLOT_EN0 + k, e->x - g_game.cam_x, e->y - e->z, e->facing_left, 3);
        } else {
            FxObj *f = &g_fx[k];
            int16_t sx = f->x - g_game.cam_x, sy = f->y - f->z;
            int slot = (f->kind == FXK_SHOT) ? SLOT_FX1 : SLOT_FX0;
            uint16_t fid = slots[slot].fid;
            const AnimDef *a = &fxa[f->fx_id];
            uint8_t ready = (fid != NO_FID && fid >= a->start_fid && fid < a->start_fid + a->n_frames);
            if (f->kind == FXK_SPARK || (f->kind == FXK_EXPLODE && !ready)) {
                uint16_t t = (uint16_t)(TILE_SPARKS + (f->timer >= 8 ? 0 : (f->timer >= 4 ? 9 : 18)));
                sat_push(sx - 12, sy - 12, 0x0A, TILE_ATTR(3, 1, 0, f->facing_left, t));
            } else if (f->kind == FXK_ORB) {
                if (f->timer > 64 || (g_game.frame & 2)) sat_push(sx - 8, sy - 15, 0x05, TILE_ATTR(3, 1, 0, 0, TILE_DOME));
            } else if (f->kind == FXK_HEALTH) {
                if (f->timer > 64 || (g_game.frame & 2)) sat_push(sx - 12, sy - 15, 0x09, TILE_ATTR(3, 1, 0, 0, TILE_PILL + ((g_game.frame & 2) ? 6 : 0)));
            } else if (ready) {
                uint8_t pal = (f->kind == FXK_POWER) ? big_pal : 3;
                if (f->fx_id == FX_OPTIC) {     /* the beam: 32-pixel links up to the edge of the screen */
                    for (int16_t x = sx; f->facing_left ? x > 0 : x < 320; x += f->facing_left ? -32 : 32) {
                        sat_picture(slot, x, sy, f->facing_left, pal);
                    }
                } else {
                    sat_picture(slot, sx, sy, f->facing_left, pal);
                }
            }
        }
    }
    for (int i = 0; i < MAX_PLAYERS; i++) if (g_players[i].active)
        sat_push(g_players[i].x - g_game.cam_x - 16, g_players[i].y - 4, 0x0C, TILE_ATTR(3, 1, 0, 0, TILE_SHADOW));
    for (int i = 0; i < MAX_ENEMIES; i++) if (g_enemies[i].active && !(g_enemies[i].enter && g_enemies[i].enter < ENTER_SEEN)) {
        Enemy *e = &g_enemies[i];
        int16_t w = e->is_boss ? 10 : 0;
        sat_push(e->x - g_game.cam_x - 16 - w, e->y - 4, 0x0C, TILE_ATTR(3, 1, 0, 0, TILE_SHADOW));
        if (w) sat_push(e->x - g_game.cam_x - 16 + w, e->y - 4, 0x0C, TILE_ATTR(3, 1, 0, 0, TILE_SHADOW));
    }
    budget += 700;
    sat_finish();

    scroll_ax = g_game.cam_x; scroll_bx = g_game.cam_x >> 1; scroll_y = 0;
    if (g_game.screen_shake) {
        int16_t s = (g_game.screen_shake & 2) ? 2 : -2;
        g_game.screen_shake--;
        scroll_ax += s; scroll_bx += s;
        if (scroll_ax < 0) scroll_ax = 0;
        if (scroll_bx < 0) scroll_bx = 0;
        scroll_y = (g_game.screen_shake & 1) ? 2 : 0;
    }
}

uint16_t commit_late, commit_busy;
static uint16_t sc_ya, sc_yb;       /* a scene's own scrolling; dark = the display is off */
static uint8_t  scene_dark;

void render_commit(void) {
    __asm__ volatile("move #0x2700, %sr");
    /* Never DMA while the Z80 reads the cartridge: a console then spoils the data and the RAM it comes from. Normally it was told in
     * time and has finished; after a long frame it may not have, and is stopped for the duration */
    z80_bus_lock();
    ZDMA = 1;
    uint8_t busy = ZBUSY;
    if (busy) commit_busy++; else z80_bus_unlock();
    if (dma_n) {
        const DmaCmd *d = dmaq;
        for (uint8_t n = dma_n; n; n--, d++) {
            const uint32_t *l = (const uint32_t *)d;
            VDP_CTRL32 = l[0]; VDP_CTRL32 = l[1]; VDP_CTRL32 = l[2];
            VDP_CTRL = d->cmd1; VDP_CTRL = d->cmd2;
        }
        dma_n = 0;
        vdp_reg(15, 2);
    }
    if (scene_on) { vdp_set_vsram_write(0); VDP_DATA = sc_ya; VDP_DATA = sc_yb; }
    else vdp_set_scroll(scroll_ax, scroll_bx, scroll_y, scroll_y);
    if (busy) { ZDMA = 0; z80_bus_unlock(); } else z80_dma_flag(0);
    __asm__ volatile("move #0x2000, %sr");
    if (*(volatile uint8_t *)0xC00008 < 224 && !scene_dark) commit_late++;     /* for tools/check.py: should never happen */
}

/* Menus: text and colours only; the sprites stay as they are */
static void menu_update(void) {
    budget = BLANK_BYTES;
    dma_n = 0;
    colours_update();
    scr_send();
}

void render_fade_wait(void) {
    render_fade(-1);
    while (fade_level) {
        menu_update();
        vdp_wait_vblank();
        render_commit();
        audio_update();
    }
}

/* ------------------------------------------------------------------ title */

/* ------------------------------------------------------------------ character select: laid out as in the arcade */
static uint8_t sel_drawn[6];
static const uint8_t SEL_X[6] = { 4, 14, 24, 7, 18, 29 }, SEL_Y[6] = { 5, 5, 5, 18, 18, 18 };
static const uint16_t SEL_PEN15[6] = { 0x0608, 0x0000, 0x0A60, 0x080C, 0x0000, 0x0EEE };     /* colour 15, only seen in the portraits */
#define SEL_GREY  1U            /* six portraits in grey, then in colour, then plain tiles: background, the players' frames */
#define SEL_COL   385U
#define SEL_PLAIN 769U

static int text_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

void render_select_screen(void) {
    static const uint8_t GREY[8] = { 1, 4, 5, 6, 7, 8, 9, 3 }, PLAIN[3] = { 15, 11, 8 };
    screen_begin();
    set_line(0, HUD_PAL0);
    pal_want[0] = pal_want[15] = 0x0A88;
    for (int i = 0; i < 8; i++) pal_want[16 + GREY[i]] = (uint16_t)(i << 1 | i << 5 | i << 9);
    pal_want[16 + 2] = 0x0400;
    pal_want[16 + 11] = pal_want[11]; pal_want[16 + 8 + 4] = pal_want[8];
    vdp_dma_vram(PORTRAITS64_ADDR, SEL_COL * 32, 6 * 64 * 16);
    for (int h = 0; h < 6; h++) {
        uint8_t pen[16];
        pen[0] = 0;
        for (int i = 1; i < 16; i++) {
            uint16_t c = i == 15 ? SEL_PEN15[h] : HERO_PALS_MD[h][i];
            pen[i] = GREY[(3 * (c >> 1 & 7) + 4 * (c >> 5 & 7) + (c >> 9 & 7)) >> 3];
        }
        for (int i = 0; i < 256; i++) lut_p2.lut[i] = (uint8_t)(pen[i >> 4] << 4 | pen[i & 15]);
        remap_bytes((const uint8_t *)PORTRAITS64_ADDR + h * 2048, slot_buf, lut_p2.lut, 2048);
        vdp_dma_vram((uint32_t)slot_buf, (uint16_t)((SEL_GREY + h * 64) * 32), 1024);
        sel_drawn[h] = 255;
    }
    lut_p2.which = 0;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 32; k++) slot_buf[i * 32 + k] = (uint8_t)(PLAIN[i] * 17);
    vdp_dma_vram((uint32_t)slot_buf, (uint16_t)(SEL_PLAIN * 32U), 3 * 16);
    /* "1P" and "2P" on the frames' colours */
    for (int i = 0; i < 4; i++) {
        const uint8_t *from = (const uint8_t *)HUD_TILES_ADDR + (i & 1 ? 'P' - 32 : 17 + (i >> 1)) * 32;
        uint8_t back = i < 2 ? 11 : 12;
        for (int k = 0; k < 32; k++) {
            uint8_t b = from[k];
            slot_buf[i * 32 + k] = (uint8_t)((b >> 4 ? b & 0xF0 : back << 4) | (b & 15 ? b & 15 : back));
        }
    }
    vdp_dma_vram((uint32_t)slot_buf, (uint16_t)((SEL_PLAIN + 3) * 32U), 4 * 16);
    /* the blue boxes behind the text */
    vdp_reg(15, 2);
    vdp_set_vram_write(VRAM_PLANE_B + 15 * 128 + 6 * 2);
    for (int i = 0; i < 30; i++) VDP_DATA = (i == 20) ? 0x8000 : (uint16_t)(0x8000 | (SEL_PLAIN + 1));
    render_text(7, 15, "SELECT YOUR PLAYER   TIME:");
    for (int x = 7; x < 33; x++) scr[15][x] |= 0x2000;     /* white on blue */
    screen_end(0);
}

static void sel_draw(int h, uint8_t who) {      /* 0 = nobody, 1, 2 = that player */
    int x = SEL_X[h], y = SEL_Y[h];
    uint16_t w = (uint16_t)(0x8000 | (SEL_PLAIN + who));
    scr_block(x, y, 8, 8, who ? TILE_ATTR(1 + who, 1, 0, 0, SEL_COL + h * 64) : TILE_ATTR(1, 1, 0, 0, SEL_GREY + h * 64));
    for (int i = -1; i < 9; i++) { scr_put(x + i, y - 1, w); scr_put(x + i, y + 9, w); scr_put(x + i, y + 8, 0x8000); }
    for (int i = 0; i < 9; i++) { scr_put(x - 1, y + i, w); scr_put(x + 8, y + i, w); }
    for (int i = 2; i < 6; i++) scr_put(x + i, y - 2, w);
    if (who) {
        for (int i = 0; i < 2; i++) scr_put(x + 3 + i, y - 1, (uint16_t)(0xA000 | (SEL_PLAIN + 1 + who * 2 + i)));
        set_line(1 + who, HERO_PALS_MD[h]);
        pal_want[(1 + who) * 16 + 15] = SEL_PEN15[h];
    }
    render_text(x + 4 - (text_len(HERO_FULL[h]) + 1) / 2, y + 8, HERO_FULL[h]);
}

void render_select_refresh(void) {
    uint8_t p2 = g_game.sel_p2_joined ? g_game.sel_p2 : 255;
    for (int h = 0; h < 6; h++) {
        uint8_t who = (h == g_game.sel_p1 && !(h == p2 && (g_game.frame & 16))) ? 1 : h == p2 ? 2 : 0;
        if (sel_drawn[h] != who) { sel_drawn[h] = who; sel_draw(h, who); }
    }
    uint16_t t = (uint16_t)((g_game.mode_timer + 59) / 60);
    scr_put(33, 15, (uint16_t)(0x2000 | hud_tile((uint16_t)(16 + t / 10))));
    scr_put(34, 15, (uint16_t)(0x2000 | hud_tile((uint16_t)(16 + t % 10))));
    render_text(24, 1, p2 != 255 ? "               " : (g_game.frame & 32) ? "2P PRESS START " : "2P             ");
    menu_update();
}

/* ------------------------------------------------------------------ the arcade's story scenes
 * tools/convert_scenes.py makes one stream of each: every frame says what is sent to video memory, how the lines of the two planes
 * are scrolled, colours, sprites and sounds. Frames are packed (tools/scenelz.c) and unpacked into a ring in RAM, from where the
 * DMA takes them. Scenes and their speech lie beyond the first 4 MB; while one plays, two 512 KB pages are switched in. */
#define SC_NO_SPLIT 14          /* sprites at the edges: the arcade's picture is 288 wide */
static uint8_t  scene_mode;     /* 0 full screen, 1 in the stage with its status bar, 2 full screen with the players */
static uint8_t  sc_base, sc_n;              /* where its sprites are in the list */
static const uint16_t *sc_src;
static uint16_t sc_hold;
static uint16_t sc_pose;                    /* what the players do: HANIM_*, 0x100 = to the left, 0x200 = no shadow */
static int16_t  sc_x, sc_y;
static struct { int16_t x, y; } sc_off[MAX_PLAYERS];    /* how far ours are from where the arcade's stood */
static uint8_t  sc_track;

/* One packed frame: place in the ring, then { literals, matching words, the literals, place of the match } ... 0 */
static const uint16_t *scene_unpack(const uint16_t *src, uint16_t *dst, const uint16_t *ring) {
    register const uint16_t *s __asm__("a0") = src;
    register uint16_t *d __asm__("a1") = dst;
    register const uint16_t *r __asm__("a3") = ring;
    __asm__ volatile(
        "1: moveq #0,%%d0\n"
        "moveq #0,%%d1\n"
        "move.b (%0)+,%%d0\n"
        "move.b (%0)+,%%d1\n"
        "move.w %%d0,%%d2\n"
        "neg.w %%d0\n"
        "add.w %%d0,%%d0\n"
        "lea 2f(%%pc),%%a4\n"
        "jmp (%%a4,%%d0.w)\n"
        ".rept 255\n"
        "move.w (%0)+,(%1)+\n"
        ".endr\n"
        "2: add.w %%d1,%%d1\n"
        "beq.w 4f\n"
        "move.w (%0)+,%%d2\n"
        "add.w %%d2,%%d2\n"
        "lea (%2,%%d2.w),%%a2\n"
        "neg.w %%d1\n"
        "lea 3f(%%pc),%%a4\n"
        "jmp (%%a4,%%d1.w)\n"
        ".rept 255\n"
        "move.w (%%a2)+,(%1)+\n"
        ".endr\n"
        "3: bra.w 1b\n"
        "4: tst.w %%d2\n"
        "bne.w 1b\n"
        : "+a"(s), "+a"(d) : "a"(r) : "d0", "d1", "d2", "a2", "a4", "cc", "memory");
    return s;
}

static void scene_send(void) {          /* the list so far goes out in the next blank */
    vdp_wait_vblank();
    render_commit();
    audio_update();
    budget = BLANK_BYTES;
}

/* Unpacks the next frame and puts it on the DMA list. 0 = the scene is over, 1 = only tiles for later, 2 = a picture */
static uint8_t scene_next(void) {
    if (*sc_src == 0xFFFF) return 0;
    const uint16_t *ring = (const uint16_t *)common_fx, *w = ring + *sc_src;
    sc_src = scene_unpack(sc_src + 1, (uint16_t *)w, ring);
    uint16_t flags = *w++;
    sc_hold = *w++;
    if (flags & 1) {
        for (int i = 0; i < 64; i++) if (!scene_mode || (i >> 4) != 2) pal_want[i] = w[i];
        w += 64;
        pal_dirty = 1;
    }
    if (flags & 2) {
        uint32_t *t = (uint32_t *)slot_room(SLOT_FX0);
        sc_ya = *w++; sc_yb = *w++;
        for (uint16_t n = *w++; n; n--) {
            uint16_t lines = *w++;
            uint32_t v = *(const uint32_t *)w;
            w += 2;
            while (lines--) *t++ = v;
        }
        dma_put((uint32_t)slot_room(SLOT_FX0), VRAM_HSCROLL, 448, 2, 0);
    }
    if (flags & 4) {
        uint8_t n = (uint8_t)*w++;
        SatEntry *e = sat_buf + sc_base;
        if (sc_n) e[sc_n - 1].size_link |= sc_base + sc_n;
        for (uint8_t i = sc_n; i < n; i++) { e[i].y = 0; e[i].size_link = sc_base + i + 1; e[i].attr = 0; e[i].x = 0; }
        for (uint8_t f = 0; f < 4; f++) {
            uint16_t *o = (uint16_t *)e + f;
            for (uint8_t i = n; i; i--, o += 4) *o += *w++;
        }
        sc_n = n;
        if (n) e[n - 1].size_link &= 0xFF00;
    }
    if (flags & 8) for (uint16_t n = *w++; n; n--) {
        uint8_t id = (uint8_t)*w, what = (uint8_t)(*w++ >> 8);
        if (what == 1) { if (id == BGM_NONE) bgm_stop(); else bgm_play(id); }
        else audio_note(what, id);
    }
    if (flags & 16) { sc_pose = *w++; sc_x = (int16_t)*w++; sc_y = (int16_t)*w++; }
    for (uint16_t n = *w++; n; n--) {
        uint16_t to = w[0], step = w[1], len = w[2];
        w += 3;
        if (dma_n > DMA_MAX - 6) scene_send();
        dma_put((uint32_t)w, to, len, (uint8_t)step, 0);
        w += len;
    }
    return (flags & 0x80) ? 1 : 2;
}

static void scene_players(void) {
    uint8_t pose = (uint8_t)sc_pose;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        const AnimDef *ad = &HERO_ANIM_TABLE[p->hero_id][pose];
        if (p->state != pose || !sc_track) {
            p->state = pose;
            p->anim_idx = 0;
            p->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
        } else anim_step(ad, &p->anim_idx, &p->anim_timer, pose != HANIM_BACKDOWN);
        p->cur_fid = ad->start_fid + p->anim_idx;
        if (!sc_track) {
            sc_off[i].x = (int16_t)(scene_mode == 1 && pose != HANIM_DROP ? p->x - g_game.cam_x - sc_x : i * 28);
            sc_off[i].y = (int16_t)(scene_mode == 1 && pose != HANIM_DROP ? p->y - sc_y : i * -10);
        }
        if (pose == HANIM_WALK) {               /* on the way they come to where the arcade's are */
            int16_t tx = (int16_t)(i * 28), ty = (int16_t)(i * -10);
            for (int k = 0; k < 2; k++) {
                if (sc_off[i].x < tx) sc_off[i].x++; else if (sc_off[i].x > tx) sc_off[i].x--;
            }
            if (sc_off[i].y < ty) sc_off[i].y++; else if (sc_off[i].y > ty) sc_off[i].y--;
        }
        slot_want(SLOT_P1 + i, p->cur_fid, (i == 0 || p->hero_id == g_players[0].hero_id) ? 255 : p->hero_id);
    }
    sc_track = 1;

    sat_count = (uint8_t)(sc_base + sc_n);
    for (int i = MAX_PLAYERS - 1; i >= 0; i--) if (g_players[i].active) {
        uint8_t pal = (i == 0 || g_players[i].hero_id == g_players[0].hero_id) ? 2 : 3;
        sat_picture(SLOT_P1 + i, sc_x + sc_off[i].x, sc_y + sc_off[i].y, (uint8_t)(sc_pose >> 8 & 1), pal);
    }
    if (!(sc_pose & 0x200)) for (int i = 0; i < MAX_PLAYERS; i++) if (g_players[i].active)
        sat_push(sc_x + sc_off[i].x - 16, sc_y + sc_off[i].y - 4, 0x0C, TILE_ATTR(3, 1, 0, 0, TILE_SHADOW));
}

/* The list: the edges, then whatever was put behind the scene's sprites, then those */
static void scene_sprites(void) {
    uint8_t own = (uint8_t)(sc_base + sc_n), first = sc_n ? sc_base : 0;
    SatEntry *edge_last = &sat_buf[sc_base - 1];
    if (sat_count > own) {
        edge_last->size_link = (edge_last->size_link & 0xFF00) | own;
        sat_buf[sat_count - 1].size_link = (sat_buf[sat_count - 1].size_link & 0xFF00) | first;
    } else edge_last->size_link = (edge_last->size_link & 0xFF00) | first;
    dma_put((uint32_t)sat_buf, VRAM_SAT, (uint16_t)(sat_count * 4), 2, 0);
}

static void scene_pages(uint8_t a, uint8_t b) { BANK_300000 = a; BANK_380000 = b; }

/* The two players' colours in line 3 of a scene: the nearest ones there are */
static void scene_pens(const uint16_t *want, uint8_t *pen) {
    pen[0] = 0;
    for (int i = 1; i < 16; i++) {
        uint16_t c = want[i], best = 0xFFFF;
        for (int k = 1; k < 14; k++) {
            uint16_t o = pal_want[48 + k];
            int16_t r = (int16_t)((c >> 1 & 7) - (o >> 1 & 7)), g = (int16_t)((c >> 5 & 7) - (o >> 5 & 7)), b = (int16_t)((c >> 9 & 7) - (o >> 9 & 7));
            uint16_t d = (uint16_t)(3 * r * r + 5 * g * g + 2 * b * b);
            if (d < best) { best = d; pen[i] = (uint8_t)k; }
        }
    }
}

/* Plays a scene to its end. Returns 1 if one of the buttons in `skip` cut it short. The last picture stays. */
uint8_t render_scene(uint8_t id, uint16_t skip) {
    const SceneDef *s = &SCENES[id];
    uint8_t mode = g_game.mode, r = 0, skipped = 0;
    uint32_t due;
    g_game.mode = MODE_SCENE;
    dark();                                 /* until the first picture is there */
    scene_on = scene_dark = 1;
    scene_mode = s->mode;
    dma_n = 0; budget = BLANK_BYTES;
    __asm__ volatile("move #0x2700, %sr");
    vdp_reg(11, 3);                         /* every line has its own scroll */
    vdp_set_vram_write(0);
    for (int i = 0; i < 16; i++) VDP_DATA = 0;
    for (int i = 0; i < 8 * 16; i++) VDP_DATA = 0xFFFF;             /* the edges */
    vdp_clear_plane(VRAM_PLANE_A, 0x8000);
    vdp_clear_plane(VRAM_PLANE_B, 0x8000);
    vdp_dma_vram(HUD_TILES_ADDR, TILE_HUD_BASE * 32, HUD_TILES_LEN / 2);
    if (scene_mode == 1) {                  /* the status bar's ground gets a colour: something may move behind it */
        const uint8_t *f = (const uint8_t *)HUD_TILES_ADDR;
        for (uint16_t i = 0; i < 72 * 32; i++) {
            uint8_t b = f[i];
            if (!(b & 0xF0)) b |= 0x40;
            if (!(b & 0x0F)) b |= 0x04;
            slot_buf[i] = b;
        }
        vdp_dma_vram((uint32_t)slot_buf, TILE_HUD_BASE * 32, 72 * 16);
    }
    vdp_reg(15, 2);
    __asm__ volatile("move #0x2000, %sr");
    for (int i = 0; i < NUM_VRAM_SLOTS; i++) render_slot_clear(i);
    lut_p2.which = 0;
    common_done = 0;                        /* its place is the ring now */
    fade_level = 8; fade_dir = 0; flash = 0;
    for (int i = 0; i < 64; i++) pal_want[i] = 0;
    if (scene_mode) for (int i = 0; i < 16; i++) pal_want[32 + i] = HERO_PALS_MD[g_players[0].hero_id][i];
    pal_dirty = 1;

    scene_pages((uint8_t)(8 + s->pcm), s->page);
    sc_src = (const uint16_t *)(0x380000UL + s->offset);
    sc_n = 0; sc_track = 0;
    for (uint32_t *z = (uint32_t *)common_fx, *end = z + sizeof common_fx / 4; z < end; ) *z++ = 0;     /* as the packer found it */
    sat_count = 0;
    if (scene_mode == 1) { sc_base = 1; sat_push(319, 223, 0, 0); sat_buf[0].y = 0; }
    else {
        sc_base = SC_NO_SPLIT;
        for (int i = 0; i < 7; i++) { sat_push(0, i * 32, 0x07, 0x8000 | 1); sat_push(304, i * 32, 0x07, 0x8000 | 1); }
    }

    due = vblank_count;
    for (;;) {
        budget = BLANK_BYTES;
        dma_n = 0;
        if ((int32_t)(vblank_count + 1 - due) >= 0) {   /* the coming blank shows it */
            r = scene_next();
            if (!r) break;
            if (r == 2) due += 1 + sc_hold;
        }
        if (scene_dark && r == 2) {
            if (scene_mode == 1) {
                for (int i = 0; i < 16; i++) hud_want[i] = HUD_PAL0[i];
                scr_plane = VRAM_WINDOW;
                scr_fill(hud_tile(64));
                hud_hero[0] = hud_hero[1] = 255;
                render_hud();
                scr_dirty = 0;
                scene_send();
                for (int y = 0; y < 4; y++) vdp_dma_vram((uint32_t)scr[y], (uint16_t)(VRAM_WINDOW + y * 128), 40);
                vdp_set_hud_mode(1);
            }
        }
        sat_count = (uint8_t)(sc_base + sc_n);
        if (scene_mode && (r == 2 || !scene_dark)) scene_players();
        scene_sprites();
        colours_update();
        vdp_wait_vblank();
        render_commit();
        if (scene_dark && r == 2) {
            vdp_reg(1, 0x74);
            scene_dark = 0;
            due = vblank_count + 1 + sc_hold;
        }
        g_game.frame++;
        audio_update();
        frame_inputs();
        if ((g_game.pad1_trig | g_game.pad2_trig) & skip) { skipped = 1; break; }
    }
    /* the pages go back when the Z80 has let go of them */
    audio_note(2, SND_SILENT); audio_note(3, SND_SILENT);
    for (int i = 0; i < 3; i++) scene_send();
    scene_pages(6, 7);
    g_game.mode = mode;
    return skipped;
}

/* The title: the last picture of the scene with the logo, and the arcade's letters on it */
static void title_text(int16_t x, int16_t y, const char *s) {
    static const char have[] = LETTERS_TEXT;
    for (; *s; s++, x += 8) for (uint8_t k = 0; have[k]; k++) if (have[k] == *s) {
        sat_push(x, y, 0, TILE_ATTR(LETTERS_LINE, 1, 0, 0, LETTERS_TILE + k));
        break;
    }
}

void render_title_screen(void) { vdp_wait_vblank(); vdp_dma_vram(LETTERS_ADDR, (uint16_t)(LETTERS_TILE * 32U), LETTERS_LEN / 2); vdp_reg(15, 2); z80_dma_flag(0); }

void render_title_update(void) {
    budget = BLANK_BYTES;
    dma_n = 0;
    sat_count = (uint8_t)(sc_base + sc_n);
    if (g_game.frame & 32) {
        if (g_game.stage) {
            char s[2] = { (char)('1' + g_game.stage), 0 };
            title_text(88, 124, "START FROM STAGE");
            title_text(224, 124, s);
        } else title_text(116, 124, "PRESS START");
    }
    scene_sprites();
    colours_update();
}
