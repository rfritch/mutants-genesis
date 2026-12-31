/* Main loop: title, select, stages, ending */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

GameState g_game;
Player    g_players[MAX_PLAYERS];
Enemy     g_enemies[MAX_ENEMIES];
FxObj     g_fx[MAX_FX];



void frame_inputs(void) {
    g_game.pad1_prev = g_game.pad1;
    g_game.pad2_prev = g_game.pad2;
    g_game.pad1 = joy_read_port(&IO_DATA1);
    g_game.pad2 = joy_read_port(&IO_DATA2);
    g_game.pad1_trig = (uint16_t)(g_game.pad1 & ~g_game.pad1_prev);
    g_game.pad2_trig = (uint16_t)(g_game.pad2 & ~g_game.pad2_prev);
}

#define ANY_TRIG (g_game.pad1_trig | g_game.pad2_trig)

static uint8_t start_at;        /* stage picked on the title screen */
static uint8_t title_go;        /* a button cut the logo's entrance short: that is the start already */

#define ANY_BUTTON  (BTN_START | BTN_B | BTN_C)

/* The arcade's story up to the logo, which stays as the title */
static void to_title(uint8_t story) {
    g_game.stage = start_at = 0;
    if (story) render_scene(SCENE_INTRO, ANY_BUTTON);
    title_go = render_scene(SCENE_LOGO, ANY_BUTTON);
    g_game.mode = MODE_TITLE;
    g_game.mode_timer = 0;
    g_game.frame = 32;
    render_title_screen();
}

static void start_stage(uint8_t stage) {
    g_game.stage = stage;
    g_game.mode = MODE_PLAY;
    g_game.pause = 0;
    g_game.screen_shake = 0;
    g_game.flash_frames = 0;
    g_game.cam_x = (stage == 7) ? 96 : 0;
    g_game.stage_wA_tiles = ((const uint16_t *)(STAGE_ADDRS[stage] + 64))[0];
    g_game.start_x = floor_from(g_game.cam_x + 64, 172);
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        uint32_t score = p->score;
        uint8_t lives = p->lives, powers = p->powers;
        combat_init_player(i, p->hero_id, g_game.start_x + i * 24, 172 + i * 24);
        p->score = score;
        p->lives = lives;
        p->powers = powers;
        combat_least_powers(i);
    }
    /* they jump in, except where they fall down into the cave and where Magneto waits */
    g_game.entrance = (stage == 5 || stage == 7) ? 0 : 27;
    if (g_game.entrance) combat_entrance();
    render_load_stage(stage);
    enemies_init_stage(stage);
    if (stage != 7) bgm_play((uint8_t)(BGM_STAGE1 + stage));
}

/* What the arcade shows when a stage is won; t: pictures since then. Then the next stage begins at once. */
static void stage_won(uint16_t t) {
    uint8_t s = g_game.stage, look = 0;
    if (t == 0) { bgm_stop(); if (s == 0 || s == 1 || s == 5) bgm_play(BGM_CLEAR); }
    switch (s) {
        case 0:                                     /* out to the right */
            if (t >= 20) combat_walk_out();
            else combat_animate_players(HANIM_IDLE);
            if (t < 259) return;
            break;
        case 1:
        case 5:                                     /* Professor X calls */
            look = (s == 1) ? t >= 285 : t >= 222;
            combat_animate_players(look ? HANIM_VICTORY : HANIM_IDLE);
            if (t == 224 && s == 1) bgm_play(BGM_CALL);
            if (t == (s == 1 ? 287 : 223)) sfx_play(SFX_VOX_CALL, 9);
            if (t < (s == 1 ? 352 : 298)) return;
            render_scene(s == 1 ? SCENE_AFTER2 : SCENE_AFTER6, BTN_START);
            break;
        default:
            combat_animate_players(HANIM_IDLE);
            if (t < (s == 7 ? 146 : 24)) return;    /* whoever is in the air lands first */
            if (s == 2) render_scene(SCENE_AFTER3, BTN_START);
            if (s == 3 && !render_scene(SCENE_AFTER4, BTN_START)) render_scene(SCENE_AFTER4B, BTN_START);
            if (s == 4 && !render_scene(SCENE_AFTER5, BTN_START) && !render_scene(SCENE_AFTER5B, BTN_START)) render_scene(SCENE_FALL, BTN_START);
            if (s == 6) render_scene(SCENE_AFTER7, BTN_START);
            if (s == 7) { render_scene(SCENE_ENDING, BTN_START); bgm_stop(); to_title(1); return; }
    }
    start_stage((uint8_t)(s + 1));
}

/* One player's cursor on the 3x2 board of heroes. Two players can't take the same one. */
static void select_cursor(uint8_t *sel, uint8_t *locked, uint16_t trig, uint8_t other) {
    if (*locked) return;
    uint8_t s = *sel;
    if (trig & BTN_RIGHT) s = (uint8_t)(s % 3 == 2 ? s - 2 : s + 1);
    if (trig & BTN_LEFT)  s = (uint8_t)(s % 3 == 0 ? s + 2 : s - 1);
    if (trig & (BTN_UP | BTN_DOWN)) s = (uint8_t)((s + 3) % 6);
    if (s != *sel) { *sel = s; sfx_play(SFX_SELECT, 3); }
    if ((trig & (BTN_B | BTN_C | BTN_START)) && s != other) { *locked = 1; sfx_play(SFX_VOX_NAME + s, 8); }
}

static void play_frame(void) {
    if (!g_game.pause) {
        if (g_game.mode == MODE_PLAY) {
            if (g_game.entrance) { g_game.entrance--; combat_entrance(); }
            else { combat_update_players(); enemies_update(); }
        }
        combat_update_fx();
    }
    render_prepare();
}

int main(void) {
    vdp_init();
    audio_init();
    __asm__ volatile("move #0x2000, %sr");

    g_game.pad1 = joy_read_port(&IO_DATA1);     /* no press on the first frame */
    g_game.pad2 = joy_read_port(&IO_DATA2);
    g_game.sel_p1 = HERO_WOLVERINE;
    g_game.sel_p2 = HERO_CYCLOPS;
    g_game.hi_score = 20000;
    to_title(1);
    for (;;) {
        vdp_wait_vblank();
        render_commit();
        g_game.frame++;
        audio_update();
        frame_inputs();

        switch (g_game.mode) {
            case MODE_TITLE:
                if (ANY_TRIG & (BTN_RIGHT | BTN_A | BTN_LEFT)) {
                    start_at = (uint8_t)((start_at + ((ANY_TRIG & BTN_LEFT) ? 7 : 1)) & 7);
                    g_game.stage = start_at;
                    sfx_play(SFX_SELECT, 4);
                }
                render_title_update();
                if (ANY_TRIG) g_game.mode_timer = 0;
                if (++g_game.mode_timer > 1200) { bgm_stop(); to_title(1); break; }       /* the story again */
                if (title_go || (ANY_TRIG & ANY_BUTTON)) {
                    uint8_t by2 = !title_go && !(g_game.pad1_trig & ANY_BUTTON);
                    title_go = 0;
                    sfx_play(SFX_SELECT, 6);
                    render_fade_wait();
                    g_game.mode = MODE_SELECT;
                    g_game.sel_p1_locked = 0;
                    g_game.sel_p2_joined = by2;
                    g_game.sel_p2_locked = 0;
                    if (by2 && g_game.sel_p2 == g_game.sel_p1) g_game.sel_p2 = (uint8_t)((g_game.sel_p1 + 1) % 6);
                    g_game.stage = start_at;
                    g_game.mode_timer = 10 * 60 + 40;
                    render_select_screen();
                    bgm_play(BGM_SELECT);
                }
                break;

            case MODE_SELECT:
                select_cursor(&g_game.sel_p1, &g_game.sel_p1_locked, g_game.pad1_trig,
                              g_game.sel_p2_locked ? g_game.sel_p2 : 255);
                if (!g_game.sel_p2_joined) {
                    if (g_game.pad2_trig & (BTN_START | BTN_B)) {
                        g_game.sel_p2_joined = 1;
                        if (g_game.sel_p2 == g_game.sel_p1) g_game.sel_p2 = (uint8_t)((g_game.sel_p1 + 1) % 6);
                        sfx_play(SFX_SELECT, 5);
                    }
                } else {
                    select_cursor(&g_game.sel_p2, &g_game.sel_p2_locked, g_game.pad2_trig,
                                  g_game.sel_p1_locked ? g_game.sel_p1 : 255);
                }
                if (g_game.mode_timer) g_game.mode_timer--;
                else {                                  /* time is up: whoever is picked goes */
                    if (g_game.sel_p2_joined && g_game.sel_p2 == g_game.sel_p1) {
                        uint8_t *move = g_game.sel_p1_locked ? &g_game.sel_p2 : &g_game.sel_p1;
                        *move = (uint8_t)((*move + 1) % 6);
                    }
                    g_game.sel_p1_locked = 1;
                    g_game.sel_p2_locked = g_game.sel_p2_joined;
                }
                render_select_refresh();
                if (g_game.sel_p1_locked && (!g_game.sel_p2_joined || g_game.sel_p2_locked)) {
                    g_players[0].active = g_players[1].active = 0;
                    g_players[1].max_hp = 0;        /* a later partner gets a hero of their own */
                    combat_init_player(0, g_game.sel_p1, 64, 172);
                    if (g_game.sel_p2_joined) combat_init_player(1, g_game.sel_p2, 88, 196);
                    render_fade_wait();
                    if (g_game.stage == 0) render_scene(SCENE_OPENING, ANY_BUTTON);
                    start_stage(g_game.stage);
                }
                break;

            case MODE_PLAY:
                if ((g_players[0].active && (g_game.pad1_trig & BTN_START)) ||
                    (g_players[1].active && (g_game.pad2_trig & BTN_START))) {
                    g_game.pause ^= 1;
                    sfx_play(SFX_SELECT, 4);
                }
                play_frame();
                if (g_game.boss_defeated && (g_players[0].active || g_players[1].active)) {
                    g_game.mode = MODE_STAGE_CLEAR;
                    g_game.mode_timer = 0;
                } else if (!g_players[0].active && !g_players[1].active) {
                    g_game.mode = MODE_GAME_OVER;
                    g_game.mode_timer = 599;
                    g_game.continue_sec = 9;
                }
                break;

            case MODE_STAGE_CLEAR:
                stage_won(g_game.mode_timer++);
                if (g_game.mode == MODE_STAGE_CLEAR) play_frame();
                break;

            case MODE_GAME_OVER: {
                /* the arcade's countdown: whoever presses START goes on where they fell, with a new score */
                int who = (g_game.pad1_trig & BTN_START) ? 0 : ((g_game.pad2_trig & BTN_START) ? 1 : -1);
                g_game.continue_sec = (uint8_t)(g_game.mode_timer / 60);
                play_frame();
                if (who >= 0) {
                    uint8_t hero = (who && !g_players[1].max_hp) ? (uint8_t)((g_players[0].hero_id + 1) % 6) : g_players[who].hero_id;
                    combat_init_player(who, hero, g_game.cam_x + 70, 176);
                    combat_least_powers(who);
                    g_game.mode = MODE_PLAY;
                    sfx_play(SFX_VOX_NAME + hero, 8);
                } else if (ANY_TRIG & (BTN_B | BTN_C)) {
                    g_game.mode_timer = (g_game.mode_timer > 60) ? g_game.mode_timer - 60 : 0;      /* hurry it */
                } else if (g_game.mode_timer) g_game.mode_timer--;
                else { bgm_stop(); render_fade_wait(); to_title(0); }
                break;
            }

        }
    }
    return 0;
}
