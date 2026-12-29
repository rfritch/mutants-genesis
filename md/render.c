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

#define DMA_MAX 72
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
uint16_t sel_top_cram[48], sel_bot_cram[48];    /* select screen: lines 1-3 above and below the middle */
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
    } else if (hud_split_enabled == 2) {
        for (int i = 0; i < 48; i++) {
            sel_top_cram[i] = dim(HERO_PALS_MD[i >> 4][i & 15]);
            sel_bot_cram[i] = dim(HERO_PALS_MD[3 + (i >> 4)][i & 15]);
        }
        dma_put((uint32_t)pal_out, 0, 16, 2, 1);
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
static uint8_t common_fx[COMMON_FX_LEN] __attribute__((aligned(4)));                /* shots and explosions in the colours of now */
static uint16_t common_done;

static uint8_t *slot_room(int s) { return slot_buf + (uint16_t)(s == SLOT_P1 ? 0 : s == SLOT_P2 ? 78 : s == SLOT_FX0 ? 310 : 156) * 32; }

/* Colours are changed by a table for two pixels at once; it is made of the 16 pens that build.py stores */
typedef struct { uint8_t which, lut[256]; } Lut;
static Lut lut_p2, lut_fx, lut_fire;
static const uint8_t *lut_get(Lut *l, uint8_t n) {      /* n: 0 effects, 1 fire, 2.. heroes */
    uint8_t which = (uint8_t)(g_game.cast * 8 + n + 1);
    if (l->which != which) {
        const uint8_t *pen = (const uint8_t *)CAST_PENS_ADDR + ((uint16_t)(g_game.cast * 8 + n) << 4);
        uint8_t *o = l->lut;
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

static void screen_begin(void) {
    vdp_set_hud_mode(0);
    vdp_wait_vblank();
    z80_dma_flag(0);
    __asm__ volatile("move #0x2700, %sr");
    vdp_reg(1, 0x34);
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
static const char * const HERO_POWER[6] = { "OPTIC BLAST", "SUN BURST", "BERSERKER CLAWS", "TORNADO", "TELEPORT STRIKE", "LIGHT DOME" };
static const char * const STAGE_NAMES[8] = {
    "CITY UNDER ATTACK", "SENTINEL FACTORY", "ISLAND M", "THE CAVERN", "THE SAVAGE COAST", "THE TEMPLE",
    "ASTEROID M", "MAGNETO'S LAIR"
};
static const char * const BOSS_NAMES[8] = {      /* EN_PYRO and up */
    "PYRO", "THE BLOB", "WENDIGO", "NIMROD", "WHITE QUEEN", "JUGGERNAUT", "MONOLITH", "MAGNETO"
};
static const uint8_t STAGE_BOSS[8] = {
    EN_PYRO, EN_BLOB, EN_WENDIGO, EN_NIMROD, EN_JUGGERNAUT, EN_MONOLITH, EN_MAGNETO, EN_MAGNETO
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
    char line[15] = "              ";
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
    else if (g_game.mode == MODE_STAGE_CLEAR) render_text(13, 1, " STAGE CLEAR! ");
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

uint16_t commit_late;

void render_commit(void) {
    __asm__ volatile("move #0x2700, %sr");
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
    vdp_set_scroll(scroll_ax, scroll_bx, scroll_y, scroll_y);
    __asm__ volatile("move #0x2000, %sr");
    z80_dma_flag(0);
    if (*(volatile uint8_t *)0xC00008 < 224) commit_late++;     /* for tools/check.py: should never happen */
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
static void load_portraits(void) { vdp_dma_vram(PORTRAITS64_ADDR, 32, 6 * 64 * 16); }

#define TITLE_TILE 400
static uint8_t title_set;

static void title_heroes(uint8_t set) {
    for (int i = 0; i < 3; i++) {
        int h = set * 3 + i;
        scr_block(4 + i * 12, 13, 8, 8, TILE_ATTR(1 + i, 1, 0, 0, 1 + h * 64));
        set_line(1 + i, HERO_PALS_MD[h]);
    }
}

void render_title_screen(void) {
    screen_begin();
    load_portraits();
    /* logo: width, height, tiles, palette, map, tiles */
    const uint16_t *t = (const uint16_t *)TITLE_ADDR;
    uint16_t w = t[0], h = t[1], n = t[2];
    set_line(0, t + 4);
    const uint16_t *m = t + 20;
    for (int y = 0; y < (int)h; y++) for (int x = 0; x < (int)w; x++, m++)
        if (*m) scr[1 + y][(40 - w) / 2 + x] = (uint16_t)(0x8000 | ((*m & 0x1800) | ((*m & 0x7FF) - 1 + TITLE_TILE)));
    vdp_dma_vram(TITLE_ADDR + t[3], TITLE_TILE * 32, n * 16);
    title_set = 0;
    title_heroes(0);
    render_text(2, 24, "A:MUTANT POWER   B:ATTACK   C:JUMP");
    render_text(6, 26, "FAN PROJECT   HI SCORE");
    render_num(29, 26, g_game.hi_score, 6);
    screen_end(0);
}

void render_title_update(void) {
    uint16_t t = (uint16_t)(g_game.frame & 511);
    if (t == 240 || t == 496) render_fade(-1);
    if (t == 0 || t == 256) { title_heroes(title_set ^= 1); render_fade(1); }
    render_text(10, 22, !(g_game.frame & 32) ? "                   " : g_game.stage ? "START FROM STAGE   " : "PRESS START BUTTON ");
    if (g_game.stage && (g_game.frame & 32)) render_num(27, 22, g_game.stage + 1, 1);
    menu_update();
}

/* ------------------------------------------------------------------ character select */
static uint8_t sel_drawn1, sel_drawn2;

void render_select_screen(void) {
    screen_begin();
    load_portraits();
    set_line(0, HUD_PAL0);
    pal_want[0] = 0;
    render_text(11, 1, "SELECT YOUR X-MAN");
    for (int h = 0; h < 6; h++) {
        int x = 4 + (h % 3) * 12, y = (h < 3) ? 4 : 15;
        scr_block(x, y, 8, 8, TILE_ATTR(1 + h % 3, 1, 0, 0, 1 + h * 64));
    }
    sel_drawn1 = sel_drawn2 = 255;
    screen_end(2);
}

static void sel_frame(int h, uint16_t t, const char *tag) {     /* t: tile of the frame, 0 = none */
    int x = 3 + (h % 3) * 12, y = (h < 3) ? 3 : 14;
    uint16_t w = t ? hud_tile(t) : 0x8000;
    for (int i = 0; i < 10; i++) { scr_put(x + i, y, w); scr_put(x + i, y + 9, w); }
    for (int i = 1; i < 9; i++) { scr_put(x, y + i, w); scr_put(x + 9, y + i, w); }
    if (tag) render_text(x + 1, y, tag);
}

void render_select_refresh(void) {
    uint8_t p2 = g_game.sel_p2_joined ? g_game.sel_p2 : 255;
    uint8_t blink = (g_game.frame & 8) != 0;
    for (int h = 0; h < 6; h++) {
        uint8_t a = (h == g_game.sel_p1), b = (h == p2);
        if (a) sel_frame(h, (g_game.sel_p1_locked || blink || b) ? 66 : 65, b ? (blink ? "1P" : "2P") : "1P");
        else if (b) sel_frame(h, (g_game.sel_p2_locked || blink) ? 68 : 65, "2P");
        else sel_frame(h, 0, 0);
    }
    if (sel_drawn1 != g_game.sel_p1) {
        sel_drawn1 = g_game.sel_p1;
        render_text(2, 24, "1P                                   ");
        render_text(5, 24, HERO_FULL[g_game.sel_p1]);
        render_text(21, 24, HERO_POWER[g_game.sel_p1]);
    }
    if (sel_drawn2 != p2) {
        sel_drawn2 = p2;
        render_text(2, 26, "2P                                   ");
        if (p2 == 255) render_text(5, 26, "PRESS START TO JOIN");
        else { render_text(5, 26, HERO_FULL[p2]); render_text(21, 26, HERO_POWER[p2]); }
    }
    menu_update();
}

/* ------------------------------------------------------------------ stage card and ending: two figures side by side */
static void figure(int slot, uint16_t fid, int x, int y, uint8_t left, uint8_t pal) {
    const SprFrame *fr = &((const SprFrame *)SPR_FRAMES_ADDR)[fid];
    const uint8_t *src = (const uint8_t *)SPR_TILES_ADDR + fr->tile_off;
    unpack(src, src + ((fr->n_tiles + 1) & ~1), slot_buf, fr->n_tiles);
    vdp_dma_vram((uint32_t)slot_buf, (uint16_t)(SLOT_TILE[slot] * 32), fr->n_tiles * 16);
    slots[slot].fid = fid;
    sat_picture(slot, x, y, left, pal);
    slots[slot].fid = NO_FID;
}

static void rule(int y, uint16_t t) { for (int x = 0; x < 40; x++) scr_put(x, y, hud_tile(t)); }

static int text_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void text_centred(int y, const char *s) { render_text((40 - text_len(s)) / 2, y, s); }

void render_stage_intro_screen(void) {
    uint8_t s = g_game.stage;
    screen_begin();
    set_line(0, HUD_PAL0);
    pal_want[0] = 0;
    set_line(2, HERO_PALS_MD[g_players[0].hero_id]);
    uint8_t boss = STAGE_BOSS[s];
    set_line(3, CAST_PAL3_MD[3 + boss]);
    if (s == 7) text_centred(4, "FINAL STAGE");
    else { render_text(16, 4, "STAGE"); render_num(22, 4, s + 1, 1); }
    text_centred(6, STAGE_NAMES[s]);
    rule(8, 68); rule(22, 68);
    figure(SLOT_P1, HERO_ANIM_TABLE[g_players[0].hero_id][HANIM_IDLE].start_fid, 90, 172, 0, 2);
    figure(SLOT_EN0 + 4, ENEMY_ANIM_TABLE[3 + boss][0][EANIM_IDLE].start_fid, 230, 172, 1, 3);
    render_text(19, 15, "VS");
    render_text(11 - text_len(HERO_FULL[g_players[0].hero_id]) / 2, 24, HERO_FULL[g_players[0].hero_id]);
    render_text(29 - text_len(BOSS_NAMES[boss - EN_PYRO]) / 2, 24, BOSS_NAMES[boss - EN_PYRO]);
    screen_end(0);
}

void render_ending_screen(void) {
    screen_begin();
    set_line(0, HUD_PAL0);
    pal_want[0] = 0;
    int a = g_players[0].active ? 0 : 1;
    uint8_t h = g_players[a].hero_id, other = (uint8_t)((h + 3) % 6);
    if (g_players[1].active && a == 0) other = g_players[1].hero_id;
    set_line(2, HERO_PALS_MD[h]);
    set_line(1, HERO_PALS_MD[other]);
    text_centred(1, "MAGNETO IS DEFEATED");
    text_centred(3, "AND ASTEROID M FALLS FROM THE SKY.");
    text_centred(5, "THANKS TO THE X-MEN THE WORLD IS SAFE!");
    rule(7, 66); rule(21, 66);
    figure(SLOT_P1, HERO_ANIM_TABLE[h][HANIM_VICTORY].start_fid, 130, 164, 0, 2);
    figure(SLOT_P2, HERO_ANIM_TABLE[other][HANIM_VICTORY].start_fid, 190, 164, 1, 1);
    render_text(8, 23, "SCORE");
    render_num(14, 23, g_players[a].score, 6);
    render_text(22, 23, "HI");
    render_num(25, 23, g_game.hi_score, 6);
    text_centred(26, "PRESS START");
    screen_end(0);
}

void render_menu_idle(void) { menu_update(); }
