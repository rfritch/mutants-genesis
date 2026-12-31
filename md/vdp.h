/* Sega Genesis VDP, DMA, Shadow/Highlight, H-Int HUD Split, and 2P Joypad Hardware Layer */
#ifndef VDP_H
#define VDP_H

#include <stdint.h>

#define VDP_DATA    (*(volatile uint16_t *)0xC00000)
#define VDP_DATA32  (*(volatile uint32_t *)0xC00000)
#define VDP_CTRL    (*(volatile uint16_t *)0xC00004)
#define VDP_CTRL32  (*(volatile uint32_t *)0xC00004)

#define Z80_BUSREQ  (*(volatile uint16_t *)0xA11100)
#define Z80_RESET   (*(volatile uint16_t *)0xA11200)
#define Z80_RAM     ((volatile uint8_t *)0xA00000)

#define IO_DATA1    (*(volatile uint8_t *)0xA10003)
#define IO_DATA2    (*(volatile uint8_t *)0xA10005)
#define IO_CTRL1    (*(volatile uint8_t *)0xA10009)
#define IO_CTRL2    (*(volatile uint8_t *)0xA1000B)

/* Video memory (64 KB, addresses / 32 = tile numbers):
 *   0000-77FF  tiles    0-959   stage, streamed (0 = blank); menus: portraits, logo
 *   7800-81FF  tiles  960-1039  font (64) and status bar tiles (16)
 *   8200-85FF  tiles 1040-1071  the players' small portraits
 *   8600-BFFF  tiles 1072-1535  players and enemies (see SLOT_TILE in render.c)
 *   C000-CFFF  plane A          D000-D1FF  window (status bar, 4 rows)
 *   D200-DFFF  tiles 1680-1791  big effects
 *   E000-EFFF  plane B          F000-F7FF  tiles 1920-1983  shots
 *   F800-FA7F  sprite list      FA80-FBFF  power orb
 *   FC00-FC03  scroll           FC20-FFFF  hit sparks, health kit
 */
#define VRAM_STAGE_BASE   0x0000U
#define TILE_HUD_BASE     960U
#define TILE_P1_PORTRAIT  1040U
#define TILE_P2_PORTRAIT  1056U
#define TILE_SPR_BASE     1072U
#define TILE_FX0          1680U
#define TILE_FX1          1920U
#define TILE_PILL         2004U /* 6 + 6 tiles; 2016 is the scroll table */
#define TILE_SPARKS       2017U
#define TILE_DOME         2044U
#define TILE_SHADOW       (TILE_HUD_BASE + 72U) /* 32x8, shadow operator */

#define VRAM_PLANE_A      0xC000
#define VRAM_WINDOW       0xD000
#define VRAM_PLANE_B      0xE000
#define VRAM_SAT          0xF800
#define VRAM_HSCROLL      0xFC00

/* Tile attribute helpers (Note: PRIORITY 0x8000 = normal brightness in Shadow/Highlight mode!) */
#define TILE_ATTR(pal, pri, vf, hf, tid) \
    ((uint16_t)(((pri) << 15) | ((pal) << 13) | ((vf) << 12) | ((hf) << 11) | ((tid) & 0x07FF)))

/* Button bitmasks */
#define BTN_UP     0x0001
#define BTN_DOWN   0x0002
#define BTN_LEFT   0x0004
#define BTN_RIGHT  0x0008
#define BTN_B      0x0010   /* Attack / Punch / Slash */
#define BTN_C      0x0020   /* Jump */
#define BTN_A      0x0040   /* Mutant Power Special! */
#define BTN_START  0x0080   /* Start / Join / Pause */

extern volatile uint32_t vblank_count;
extern volatile uint16_t hud_split_enabled;
extern uint16_t pal0_hud_cram[16];
extern uint16_t pal0_bg_cram[16];

static inline void vdp_reg(uint8_t reg, uint8_t val) {
    VDP_CTRL = (uint16_t)(0x8000 | ((uint16_t)reg << 8) | val);
}

static inline void vdp_set_vram_write(uint16_t addr) {
    VDP_CTRL32 = 0x40000000UL | (((uint32_t)addr & 0x3FFF) << 16) | (((uint32_t)addr >> 14) & 3);
}

static inline void vdp_set_cram_write(uint16_t byte_off) {
    VDP_CTRL32 = 0xC0000000UL | (((uint32_t)byte_off & 0x7F) << 16);
}

static inline void vdp_set_vsram_write(uint16_t byte_off) {
    VDP_CTRL32 = 0x40000010UL | (((uint32_t)byte_off & 0x7F) << 16);
}

static inline void z80_bus_lock(void) {
    Z80_BUSREQ = 0x0100;
    while (Z80_BUSREQ & 0x0100) {}
}

static inline void z80_bus_unlock(void) {
    Z80_BUSREQ = 0x0000;
}

/* 1: the Z80 is to leave the cartridge alone. It may still be busy there for a while (ZBUSY) */
#define ZDMA  Z80_RAM[0x1F01]
#define ZBUSY Z80_RAM[0x1F02]
static inline void z80_dma_flag(uint8_t on) {
    z80_bus_lock();
    ZDMA = on;
    z80_bus_unlock();
}

static inline void vdp_wait_dma(void) {
    while (VDP_CTRL & 0x0002) {}
}

/* Bus-safe 68k -> VDP VRAM DMA (len_words = number of 16-bit words; splits safely across 128KB boundary!) */
static void vdp_dma_vram_inc(uint32_t src_addr, uint16_t dst_vram, uint16_t len_words, uint8_t inc) {
    vdp_reg(15, inc);
    while (len_words > 0) {
        /* Genesis DMA cannot cross a 128KB (0x20000) source address boundary! */
        uint32_t rem_words = (0x20000UL - (src_addr & 0x1FFFFUL)) >> 1;
        uint16_t chunk = (rem_words < (uint32_t)len_words) ? (uint16_t)rem_words : len_words;

        uint32_t src_w = src_addr >> 1;
        z80_bus_lock();
        vdp_reg(19, (uint8_t)(chunk & 0xFF));
        vdp_reg(20, (uint8_t)(chunk >> 8));
        vdp_reg(21, (uint8_t)(src_w & 0xFF));
        vdp_reg(22, (uint8_t)((src_w >> 8) & 0xFF));
        vdp_reg(23, (uint8_t)((src_w >> 16) & 0x7F));
        /* Trigger DMA write to VRAM (final write from RAM or immediate) */
        VDP_CTRL = (uint16_t)(0x4000 | (dst_vram & 0x3FFF));
        VDP_CTRL = (uint16_t)(0x0080 | ((dst_vram >> 14) & 3));
        vdp_wait_dma();
        z80_bus_unlock();

        src_addr += (uint32_t)chunk << 1;
        dst_vram += (uint16_t)(chunk * inc);
        len_words -= chunk;
    }
}

static inline void vdp_dma_vram(uint32_t src, uint16_t dst, uint16_t words) { vdp_dma_vram_inc(src, dst, words, 2); }

static void vdp_clear_vram(void) {
    vdp_reg(15, 2);
    vdp_set_vram_write(0);
    for (uint32_t i = 0; i < 32768; i++) {
        VDP_DATA = 0;
    }
}

static void vdp_init(void) {
    /* Standard H40 320x224 Genesis setup with Shadow/Highlight ON (Reg 12 = 0x89) */
    vdp_reg(0,  0x04);  /* H-Int off initially (turned on by hud_split) */
    vdp_reg(1,  0x74);  /* Display ON, VBlank IRQ ON, DMA ON, V28 (224px) */
    vdp_reg(2,  VRAM_PLANE_A >> 10);  /* Plane A = 0xC000 */
    vdp_reg(3,  VRAM_WINDOW >> 10);   /* Window  = 0xD000 */
    vdp_reg(4,  VRAM_PLANE_B >> 13);  /* Plane B = 0xE000 */
    vdp_reg(5,  VRAM_SAT >> 9);       /* SAT     = 0xF800 */
    vdp_reg(6,  0x00);
    vdp_reg(7,  0x00);  /* Backdrop = Pal 0, Color 0 */
    vdp_reg(8,  0x00);
    vdp_reg(9,  0x00);
    vdp_reg(10, 31);    /* H-Int every 32 lines (fires right at scanline 31!) */
    vdp_reg(11, 0x00);  /* Full-screen VScroll, Full-screen HScroll */
    vdp_reg(12, 0x89);  /* H40 (320px) + Shadow/Highlight Mode ON!! */
    vdp_reg(13, VRAM_HSCROLL >> 10);  /* HScroll = 0xFC00 */
    vdp_reg(14, 0x00);
    vdp_reg(15, 0x02);  /* Auto-increment = 2 bytes */
    vdp_reg(16, 0x01);  /* Plane size = 64 x 32 tiles */
    vdp_reg(17, 0x00);  /* Window H pos = 0 */
    vdp_reg(18, 0x00);  /* Window V pos = 0 (off until gameplay!) */

    vdp_clear_vram();

    /* Initialize Controller Ports 1 & 2 (TH pin = output) */
    IO_CTRL1 = 0x40;
    IO_DATA1 = 0x40;
    IO_CTRL2 = 0x40;
    IO_DATA2 = 0x40;
}

/* 0 = plain picture, 1 = status bar (window, own colours for line 0 of CRAM until scanline 32),
 * 2 = character select (CRAM lines 1-3 change below scanline 104) */
static inline void vdp_set_hud_mode(int mode) {
    hud_split_enabled = (uint16_t)mode;
    vdp_reg(18, (mode == 1) ? 0x04 : 0x00);
    vdp_reg(10, 31);
    vdp_reg(0,  mode ? 0x14 : 0x04);
}

static inline void vdp_wait_vblank(void) {
    /* Shortly before the blank the Z80 is told to leave the cartridge alone: it plays from its buffer while DMA runs.
     * render_commit() lets it go on. A short frame gets here while the last blank isn't over: lines from 224 don't count,
     * or the Z80 would be kept away for a whole frame and repeat its buffer, which squeals. */
    uint32_t cur = vblank_count;
    uint8_t told = 0;
    while (vblank_count == cur) {
        uint8_t line = *(volatile uint8_t *)0xC00008;
        if (!told && line >= 200 && line < 224) { told = 1; z80_dma_flag(1); }
    }
}

static inline void vdp_set_scroll(int16_t scroll_a_x, int16_t scroll_b_x, int16_t scroll_a_y, int16_t scroll_b_y) {
    vdp_set_vram_write(VRAM_HSCROLL);
    VDP_DATA = (uint16_t)(-scroll_a_x);
    VDP_DATA = (uint16_t)(-scroll_b_x);
    vdp_set_vsram_write(0);
    VDP_DATA = (uint16_t)scroll_a_y;
    VDP_DATA = (uint16_t)scroll_b_y;
}

/* The Z80 is kept off the bus meanwhile: on some consoles its accesses disturb what is read here */
static uint16_t joy_read_port(volatile uint8_t *port) {
    uint8_t hi, lo;
    z80_bus_lock();
    *port = 0x40;
    __asm__ volatile("nop\nnop\nnop\nnop");
    hi = *port;
    *port = 0x00;
    __asm__ volatile("nop\nnop\nnop\nnop");
    lo = *port;
    *port = 0x40;
    z80_bus_unlock();

    uint16_t btns = 0;
    if (!(hi & 0x01)) btns |= BTN_UP;
    if (!(hi & 0x02)) btns |= BTN_DOWN;
    if (!(hi & 0x04)) btns |= BTN_LEFT;
    if (!(hi & 0x08)) btns |= BTN_RIGHT;
    if (!(hi & 0x10)) btns |= BTN_B;
    if (!(hi & 0x20)) btns |= BTN_C;
    if (!(lo & 0x10)) btns |= BTN_A;
    if (!(lo & 0x20)) btns |= BTN_START;
    return btns;
}

#endif
