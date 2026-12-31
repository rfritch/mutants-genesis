/* Music and effects. The Z80 plays the samples and writes the YM2612 (tools/z80driver.py); once a frame the 68000 hands it
 * the register writes and sample notes of the song, which come from the arcade's own sound program (tools/convert_audio.py). */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "layout.h"

#define YM_A0 (*(volatile uint8_t *)0xA04000)
#define YM_D0 (*(volatile uint8_t *)0xA04001)
#define YM_A1 (*(volatile uint8_t *)0xA04002)
#define YM_D1 (*(volatile uint8_t *)0xA04003)
#define PSG   (*(volatile uint8_t *)0xC00011)

/* Z80 RAM, see z80driver.py */
#define ZQUEUE  (Z80_RAM + 0x1C00)
#define ZQWR    Z80_RAM[0x1F00]
#define ZQRD    Z80_RAM[0x1F64]
#define ZFLAG   (Z80_RAM + 0x1F04)
#define ZNEW    (Z80_RAM + 0x1F08)

#define FIFO 1024       /* a new instrument set is up to 230 writes at once; the Z80 takes 63 a frame */
static struct { uint8_t port, reg, val, pad; } fifo[FIFO];
static uint16_t fifo_in, fifo_out;
static uint16_t note[4];                /* sample to start on each stream, +1; 0 = none */

static const uint16_t *bgm_seq;
static const uint8_t  *bgm_body;
static uint16_t bgm_len, bgm_loop, bgm_pos, bgm_wait;
static uint8_t  bgm_id = BGM_NONE, sfx_prio, sfx_timer;
static uint16_t taken;                  /* stream 2 belongs to a sound of a scene so long */
static uint32_t last_frame;

static inline void ym_put(uint8_t port, uint8_t reg, uint8_t val) {
    uint16_t i = fifo_in;
    fifo[i].port = port; fifo[i].reg = reg; fifo[i].val = val;
    fifo_in = (i + 1) & (FIFO - 1);
}

static void ym_direct(uint8_t bank, uint8_t reg, uint8_t val) {
    while (YM_A0 & 0x80) {}
    if (bank) { YM_A1 = reg; __asm__ volatile("nop\nnop"); YM_D1 = val; }
    else      { YM_A0 = reg; __asm__ volatile("nop\nnop"); YM_D0 = val; }
}

void audio_init(void) {
    Z80_BUSREQ = 0x0100;
    Z80_RESET  = 0x0100;
    while (Z80_BUSREQ & 0x0100) {}

    const uint8_t *z = (const uint8_t *)Z80_DRIVER_ADDR;
    for (uint16_t i = 0; i < 0x2000; i++) Z80_RAM[i] = (i < Z80_DRIVER_LEN) ? z[i] : 0;

    /* The reset line of the Z80 resets the YM2612 as well: only after that can the chip be set up, or the DAC stays off */
    Z80_RESET  = 0x0000;
    for (volatile int d = 0; d < 64; d++) {}
    Z80_RESET  = 0x0100;
    Z80_BUSREQ = 0x0100;
    while (Z80_BUSREQ & 0x0100) {}

    ym_direct(0, 0x22, 0x00);
    ym_direct(0, 0x27, 0x00);
    for (int c = 0; c < 7; c++) ym_direct(0, 0x28, (uint8_t)c);
    for (int b = 0; b < 2; b++) for (int c = 0; c < 3; c++) {
        for (int o = 0; o < 16; o += 4) { ym_direct(b, 0x40 + o + c, 127); ym_direct(b, 0x80 + o + c, 0xFF); ym_direct(b, 0x90 + o + c, 0); }
        ym_direct(b, 0xB4 + c, 0xC0);
    }
    ym_direct(0, 0x2B, 0x80);       /* voice 6 is the DAC */
    ym_direct(0, 0x2A, 0x80);

    Z80_BUSREQ = 0x0000;

    PSG = 0x9F; PSG = 0xBF; PSG = 0xDF; PSG = 0xFF;
}

void sfx_play(uint8_t id, uint8_t prio) {
    if (id >= SFX_COUNT || (sfx_timer && prio < sfx_prio)) return;
    note[3] = id + 1;
    sfx_prio = prio;
    uint16_t f = SFX_BLOCKS[id] / 12;       /* 16 samples a block, 184 samples a frame */
    sfx_timer = (uint8_t)(f > 150 ? 150 : f + 1);     /* spoken lines are not cut off by blows */
}

void audio_note(uint8_t stream, uint16_t id) {
    note[stream] = id + 1;
    if (stream == 2) taken = SFX_BLOCKS[id] / 12 + 1;
}

void bgm_stop(void) {
    bgm_id = BGM_NONE;
    fifo_out = fifo_in;
    for (uint8_t c = 0; c < 6; c++) if (c != 3) {
        ym_put(0, 0x28, c);
        for (uint8_t o = 0; o < 16; o += 4) ym_put((c > 3) ? 2 : 0, (uint8_t)(0x80 + o + (c & 3)), 0xFF);   /* silent at once */
    }
    note[0] = note[1] = note[2] = SND_SILENT + 1;
}

void bgm_play(uint8_t id) {
    if (id == bgm_id) return;
    bgm_stop();
    if (id >= BGM_COUNT) return;
    const uint8_t *h = (const uint8_t *)(BGM_BANK_ADDR + BGM_OFFSETS[id]);
    bgm_len  = ((const uint16_t *)h)[0];
    bgm_loop = ((const uint16_t *)h)[1];
    bgm_body = h + *(const uint32_t *)(h + 4);
    bgm_seq  = (const uint16_t *)(h + 8);
    bgm_pos = bgm_wait = 0;
    ym_put(0, 0x22, 0);
    bgm_id = id;
}

uint8_t bgm_playing(void) { return bgm_id; }

static void bgm_step(void) {
    if (bgm_id == BGM_NONE) return;
    if (bgm_wait) { bgm_wait--; return; }
    if (bgm_pos >= bgm_len) {
        if (bgm_loop == 0xFFFF) { bgm_id = BGM_NONE; return; }
        bgm_pos = bgm_loop;
    }
    uint16_t s = bgm_seq[bgm_pos++];
    if (s & 0x8000) { bgm_wait = (s & 0x7FFF) - 1; return; }
    const uint8_t *b = bgm_body + ((uint32_t)s << 1);
    uint8_t n = b[0], t = b[1];
    b += 2;
    for (; n; n--, b += 2) ym_put(YM_CODES[b[0]][0], YM_CODES[b[0]][1], b[1]);
    for (; t; t--, b += 2) {
        uint16_t w = *(const uint16_t *)b;
        uint8_t st = (uint8_t)(w >> 14);
        if (st != 2 || !taken) note[st] = (w & 0x3FFF) + 1;
    }
}

/* Once a frame. A frame that took too long doesn't slow the music down. */
void audio_update(void) {
    uint32_t now = vblank_count;
    uint32_t n = now - last_frame;
    last_frame = now;
    if (sfx_timer) sfx_timer--;
    if (taken) taken--;
    for (n = (n > 3) ? 1 : n; n; n--) bgm_step();

    /* While the 68000 is in its RAM the Z80 stands still and with it the sample output: many short stops, not one long one */
    z80_bus_lock();
    uint8_t w = ZQWR, r = ZQRD;
    z80_bus_unlock();
    uint8_t room = (uint8_t)(r - w - 4) >> 2;
    while (fifo_out != fifo_in && room) {
        volatile uint8_t *q = ZQUEUE + w;
        uint8_t port = fifo[fifo_out].port, reg = fifo[fifo_out].reg, val = fifo[fifo_out].val;
        w += 4; room--;
        fifo_out = (fifo_out + 1) & (FIFO - 1);
        z80_bus_lock();
        *q++ = port; *q++ = reg; *q = val;
        ZQWR = w;
        z80_bus_unlock();
    }
    for (int s = 0; s < 4; s++) if (note[s]) {
        const uint8_t *e = (const uint8_t *)(SND_TABLE_ADDR + (uint32_t)(note[s] - 1) * 8);
        volatile uint8_t *d = ZNEW + s * 8, *flag = ZFLAG + s;
        uint8_t bank = (uint8_t)((e[0] & 0x80) ? (e[0] & 0x7F) + (0x300000UL >> 15) : e[0] + (PCM_BANK_ADDR >> 15));     /* 0x80: see BANK_300000 */
        e += 2;
        z80_bus_lock();
        *d++ = bank;
        *d++ = *e++; *d++ = *e++; *d++ = *e++; *d++ = *e++; *d++ = *e++; *d = *e;
        *flag = 1;
        z80_bus_unlock();
        note[s] = 0;
    }
}
