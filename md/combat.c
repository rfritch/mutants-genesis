/* The players: moves, combos, mutant powers; effects, shots and pickups; the camera */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

typedef struct { int8_t speed_x, speed_y, reach; } HeroStats;

static const HeroStats HERO_STATS[HERO_COUNT] = {
    /* Cyclops      */ { 2, 2, 56 },
    /* Colossus     */ { 2, 1, 62 },
    /* Wolverine    */ { 3, 2, 56 },
    /* Storm        */ { 2, 2, 60 },
    /* Nightcrawler */ { 3, 2, 56 },
    /* Dazzler      */ { 2, 2, 56 },
};

/* The arcade's way of counting: a blow takes something from the guard, and only when that is used up its owner goes down and
 * the blow shortens his bar. Heroes: bar 10, guard 3, all six alike. Against a boss the heroes' blows are worth more,
 * depending on the stage and on how many play. Each pair: bar, guard. Row 8 is the White Queen. */
#define HERO_BAR 10
#define HERO_GUARD 3
static const uint8_t BOSS_BLOW[9][2][2] = {
    { { 24, 16 }, { 20, 16 } }, { { 32, 16 }, { 26, 16 } }, { { 22, 16 }, { 22, 16 } }, { { 22, 16 }, { 22, 16 } }, { { 20, 16 }, { 20, 16 } },
    { { 28, 16 }, { 28, 16 } }, { { 28, 16 }, { 28, 16 } }, { { 16, 16 }, { 14, 16 } }, { { 28, 16 }, { 28, 16 } },
};
static const uint8_t BOSS_POWER[9][2] = { { 18, 18 }, { 26, 22 }, { 20, 20 }, { 20, 20 }, { 15, 15 }, { 22, 22 }, { 28, 28 }, { 9, 9 }, { 32, 32 } };
static int boss_row(const Enemy *e) { return (e->type == EN_WHITEQUEEN && g_game.stage == 4) ? 8 : g_game.stage; }

/* ---- animation, shared with the enemies. Returns 1 when a one-time animation has played to its end. */
int anim_step(const AnimDef *ad, uint8_t *idx, uint8_t *timer, int loop) {
    if (*timer > 1) { (*timer)--; return 0; }
    if (*idx + 1 < ad->n_frames) (*idx)++;
    else if (loop) *idx = 0;
    else { *timer = 1; return 1; }          /* stays on the last frame and keeps saying so */
    *timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid + *idx].dur;
    return 0;
}

static void player_set_state(Player *p, uint8_t st) {
    const AnimDef *ad = &HERO_ANIM_TABLE[p->hero_id][st];
    p->state = st;
    p->anim_idx = 0;
    p->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    p->state_timer = 0;
    p->hit_done = 0;
    p->cur_fid = ad->start_fid;
}

/* ---- where one can stand: holes, lava and rocks in the floor, per stage: x from, x to, lane from, lane to */
typedef struct { uint8_t stage; int16_t x0, x1, y0, y1; } LaneZone;
static const LaneZone ZONES[] = {
    { 4,  470,  750, LANE_Y_MIN, 178 },     /* pit in the sand */
    { 4,  880,  985, 182, LANE_Y_MAX },     /* boulders */
    { 4, 1270, 1345, 182, LANE_Y_MAX },
    { 4, 1460, 1670, LANE_Y_MIN, 204 },     /* edge of the second pit */
    { 5,  820, 1140, LANE_Y_MIN, 184 },     /* lava */
    { 5, 1090, 1230, 156, LANE_Y_MAX },     /* rubble at the wall */
};

void lane_clamp(int16_t x, int16_t *y) {
    int16_t lo = LANE_Y_MIN, hi = LANE_Y_MAX;
    for (unsigned i = 0; i < sizeof ZONES / sizeof ZONES[0]; i++) {
        const LaneZone *z = &ZONES[i];
        if (z->stage == g_game.stage && x >= z->x0 && x < z->x1) {
            if (z->y0 > lo) lo = z->y0;
            if (z->y1 < hi) hi = z->y1;
        }
    }
    if (*y < LANE_Y_MIN) *y = LANE_Y_MIN;
    if (*y > LANE_Y_MAX) *y = LANE_Y_MAX;
    if (*y < lo) *y = (*y + 4 > lo) ? lo : *y + 4;      /* slide around the edge, no jump */
    if (*y > hi) *y = (*y - 4 < hi) ? hi : *y - 4;
}

/* ---- effects */
FxObj *spawn_fx(uint8_t kind, uint8_t fx_id, uint8_t owner, int16_t x, int16_t y, int16_t z,
                int16_t vx, int16_t vy, uint8_t dmg, uint8_t timer, uint8_t left) {
    FxObj *f = 0;
    for (int i = 0; i < MAX_FX; i++) if (!g_fx[i].active) { f = &g_fx[i]; break; }
    if (!f) {       /* full: a spark makes room for something that matters */
        if (kind == FXK_SPARK) return 0;
        for (int i = 0; i < MAX_FX; i++) if (g_fx[i].kind == FXK_SPARK) { f = &g_fx[i]; break; }
        if (!f) return 0;
    }
    const AnimDef *ad = &FX_ANIM_TABLE[g_game.cast][fx_id];
    f->active = 1; f->kind = kind; f->fx_id = fx_id; f->owner = owner; f->facing_left = left;
    f->x = x; f->y = y; f->z = z; f->vx = vx; f->vy = vy;
    f->dmg = dmg; f->guard = 128; f->timer = timer; f->anim_idx = 0;
    f->cur_fid = ad->start_fid;
    f->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    return f;
}

static void spark(int16_t x, int16_t y, int16_t z) {
    spawn_fx(FXK_SPARK, FX_EXPLODE, 2, x, y, z, 0, 0, 0, 11, (uint8_t)(g_game.frame & 1));
}

static void add_score(int p, uint32_t pts) {
    if (p < 0 || p >= MAX_PLAYERS) return;
    Player *pl = &g_players[p];
    pl->score += pts;
    if (pl->score > g_game.hi_score) g_game.hi_score = pl->score;
}

/* Mutant powers as in the arcade: everyone starts with as many as there are players, and has at least that many when he
   gets up again; whoever joins later brings one for everybody else. Never more than 8. */
#define MAX_POWERS 8
static int players_in(void) { return (g_players[0].active != 0) + (g_players[1].active != 0); }

void combat_least_powers(int i) {
    uint8_t n = (uint8_t)players_in();
    if (g_players[i].powers < n) g_players[i].powers = n;
}

static void someone_joined(int i) {
    Player *o = &g_players[1 - i];
    if (o->active && o->powers < MAX_POWERS) o->powers++;
    combat_least_powers(i);
}

/* ---- blows */
void combat_init_player(int p_idx, uint8_t hero_id, int16_t start_x, int16_t start_y) {
    Player *p = &g_players[p_idx];
    p->active = 1;
    p->hero_id = hero_id;
    p->facing_left = 0;
    p->x = start_x; p->y = start_y; p->z = 0; p->vz = 0; p->vx = 0;
    p->hp = p->max_hp = HERO_BAR;
    p->guard = HERO_GUARD;
    p->safe_timer = 0;
    p->lives = 3;
    p->powers = 0;
    p->combo_step = 0;
    p->invuln_timer = 90;
    p->atk_buf = 0;
    p->score = 0;
    player_set_state(p, HANIM_IDLE);
    render_slot_clear(SLOT_P1 + p_idx);
}

static void enemy_state(Enemy *e, uint8_t st) {
    const AnimDef *ad = &ENEMY_ANIM_TABLE[g_game.cast][e->role][st];
    e->state = st;
    e->anim_idx = 0;
    e->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    e->cur_fid = ad->start_fid;
    e->hit_done = 0;
    e->ai_timer = 0;
}

/* the sound of a blow that lands depends on the hero and the move, as in the arcade */
static uint8_t blow_sfx(int p_idx) {
    const Player *p = &g_players[p_idx & 1];
    uint8_t m = (p->state == HANIM_ATK2) ? 1 : (p->state == HANIM_ATK3) ? 2 : (p->state == HANIM_JUMPKICK) ? 3 : 0;
    return HERO_HIT_SFX[p->hero_id][m];
}

static int is_woman(const Player *p) { return p->hero_id == HERO_STORM || p->hero_id == HERO_DAZZLER; }

void combat_damage_enemy(int e_idx, int p_idx, uint8_t bar, uint8_t guard, int dir) {
    Enemy *e = &g_enemies[e_idx];
    if (!e->active || !e->inside || e->state == EANIM_DOWN || e->state == EANIM_GETUP) return;

    e->flash_timer = 7;
    e->facing_left = (dir > 0);
    spark(e->x - dir * 10, e->y + 1, 46 + (g_game.frame & 7));
    add_score(p_idx, e->is_boss ? 50 : 100);
    if (guard < e->guard) {
        e->guard -= guard;
        if (!e->air) { enemy_state(e, EANIM_HURT); e->vx = (int16_t)(dir * 2); }
        sfx_play(blow_sfx(p_idx), 3);
        return;
    }
    /* down he goes */
    e->guard = e->full_guard;
    e->hp -= bar;
    enemy_state(e, EANIM_DOWN);
    e->air = 0;
    e->vz = 16;
    e->vx = (int16_t)(dir * 4);                 /* halves of a pixel while he is in the air */
    if (e->hp <= 0) {
        e->hp = 0;
        g_game.screen_shake = e->is_boss ? 24 : 6;
        sfx_play(e->is_boss ? SFX_VOX_KO : blow_sfx(p_idx), e->is_boss ? 9 : 4);
        add_score(p_idx, e->is_boss ? 5000 : 500);
        if (e->item) spawn_fx(e->item == 1 ? FXK_HEALTH : FXK_ORB, FX_EXPLODE, 2, e->x, e->y, 0, 0, 0, 0, 224, 0);
    } else sfx_play(e->is_boss ? SFX_BOSS_HURT : blow_sfx(p_idx), e->is_boss ? 5 : 4);
}

void combat_damage_player(int p_idx, uint8_t bar, uint8_t guard, int dir) {
    Player *p = &g_players[p_idx];
    if (!p->active || p->invuln_timer || p->safe_timer || p->state == HANIM_POWER || p->state == HANIM_KNOCKDOWN ||
        p->state == HANIM_GETUP || p->state == HANIM_VICTORY) return;

    int front = p->facing_left == (dir > 0);
    p->facing_left = (dir > 0);
    p->atk_buf = 0;
    spark(p->x, p->y + 1, 48);
    if (guard >= p->guard || p->z > 0) {        /* in the air anything brings him down */
        p->guard = HERO_GUARD;
        p->hp -= bar;
        if (p->hp < 0) p->hp = 0;
        player_set_state(p, HANIM_KNOCKDOWN);
        p->vz = front ? 19 : 12;                /* thrown 100 pixels back; hit from behind, not so far */
        p->vx = (int16_t)(dir * 5);             /* halves of a pixel while he is in the air */
        g_game.screen_shake = 6;
        if (p->hp) sfx_play(is_woman(p) ? SFX_HURT_F : SFX_HURT_M, 5);
        else       sfx_play(is_woman(p) ? SFX_DIE_F : SFX_DIE_M, 7);
    } else {
        p->guard -= guard;
        player_set_state(p, HANIM_HURT);
        p->safe_timer = 15;
        p->vx = (int16_t)(dir * 2);
        sfx_play(SFX_HIT, 4);
    }
}

/* What a hero's blow is worth to a soldier: the first two of a combo 1 of the guard, the last ends it and takes 3 of the bar;
 * a kick from the air ends it too, but takes only 1 */
static int check_melee_hit(int p_idx, int reach, uint8_t bar, uint8_t guard) {
    Player *p = &g_players[p_idx];
    int dir = p->facing_left ? -1 : 1, hit = 0;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g_enemies[i];
        if (!e->active || !e->inside || e->state == EANIM_DOWN || e->state == EANIM_GETUP) continue;
        int16_t dx = (e->x - p->x) * dir, dy = e->y - p->y;
        if (dy < 0) dy = -dy;
        if (dx >= -14 && dx <= reach + (e->is_boss ? 10 : 0) && dy <= 18) {
            const uint8_t *b = BOSS_BLOW[boss_row(e)][players_in() > 1];
            combat_damage_enemy(i, p_idx, e->is_boss ? b[0] : bar, e->is_boss ? b[1] : guard, dir);
            hit = 1;
        }
    }
    return hit;
}

/* ---- mutant powers: when none is left, one costs 3 of the 10 parts of the health bar, and takes at least 4 */
static int power_start(int i) {
    Player *p = &g_players[i];
    if (p->powers) p->powers--;
    else if (p->hp >= 4) p->hp -= 3;
    else return 0;
    player_set_state(p, HANIM_POWER);
    p->vz = 0; p->vx = 0;
    p->invuln_timer = 70;
    return 1;
}

static void power_release(int i) {
    Player *p = &g_players[i];
    int dir = p->facing_left ? -1 : 1;
    uint8_t dmg = 0, o = (uint8_t)i, l = p->facing_left;
    g_game.screen_shake = 16;
    g_game.flash_frames = 7;
    sfx_play((uint8_t)(SFX_POWER + p->hero_id), 9);
    switch (p->hero_id) {
        case HERO_CYCLOPS:
            spawn_fx(FXK_POWER, FX_OPTIC, o, p->x + dir * 14, p->y, 69, 0, 0, dmg, 36, l);
            break;
        case HERO_COLOSSUS:
            spawn_fx(FXK_POWER, FX_COLOSSUS, o, p->x, p->y, 0, 0, 0, dmg, 36, l);
            break;
        case HERO_WOLVERINE:
            spawn_fx(FXK_POWER, FX_WOLV, o, p->x + dir * 40, p->y, 44, (int16_t)(dir * 6), 0, dmg, 34, l);
            break;
        case HERO_STORM:
            spawn_fx(FXK_POWER, FX_STORM, o, p->x + dir * 48, p->y, 0, (int16_t)(dir * 4), 0, dmg, 48, l);
            break;
        case HERO_NIGHTCRAWLER:
            spawn_fx(FXK_POWER, FX_NIGHT, o, p->x, p->y, 0, 0, 0, dmg, 24, l);
            break;
        case HERO_DAZZLER:
            spawn_fx(FXK_POWER, FX_DAZZLER, o, p->x + dir * 30, p->y, 8, 0, 0, dmg, 40, l);
            break;
    }
    /* everyone on screen is caught in it */
    for (int k = 0; k < MAX_ENEMIES; k++) {
        Enemy *e = &g_enemies[k];
        int16_t sx = e->x - g_game.cam_x;
        if (e->active && sx >= -16 && sx <= 336) 
            combat_damage_enemy(k, i, e->is_boss ? BOSS_POWER[boss_row(e)][players_in() > 1] : 255, 255, (e->x >= p->x) ? 1 : -1);
    }
}

/* ---- players */
static void keep_on_screen(Player *p) {
    lane_clamp(p->x, &p->y);
    if (p->x < g_game.cam_x + 20)  p->x = g_game.cam_x + 20;
    if (p->x > g_game.cam_x + 300) p->x = g_game.cam_x + 300;
}

void combat_animate_players(void) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        const AnimDef *ad = &HERO_ANIM_TABLE[p->hero_id][p->state];
        if (p->z > 0 || p->vz) {        /* land first */
            p->z += p->vz >> 2; p->vz -= 2;
            if (p->z <= 0) { p->z = 0; p->vz = 0; player_set_state(p, HANIM_VICTORY); }
        } else if (p->state != HANIM_VICTORY) player_set_state(p, HANIM_VICTORY);
        else anim_step(ad, &p->anim_idx, &p->anim_timer, 1);
        p->invuln_timer = 0;
        p->cur_fid = HERO_ANIM_TABLE[p->hero_id][p->state].start_fid + p->anim_idx;
    }
}

static void player_update(int i) {
    Player *p = &g_players[i];
    uint16_t pad  = i ? g_game.pad2 : g_game.pad1;
    uint16_t trig = i ? g_game.pad2_trig : g_game.pad1_trig;
    const HeroStats *st = &HERO_STATS[p->hero_id];
    const AnimDef *ad = &HERO_ANIM_TABLE[p->hero_id][p->state];

    if (p->invuln_timer) p->invuln_timer--;
    if (p->safe_timer) p->safe_timer--;
    int thrown = p->state == HANIM_KNOCKDOWN && (p->z > 0 || p->vz > 0);
    if (thrown) p->x += (p->vx + (int)(g_game.frame & 1)) >> 1;
    else if (p->vx) {
        p->x += p->vx;
        if ((g_game.frame & 1) || p->z == 0) p->vx += (p->vx > 0) ? -1 : 1;
    }
    int landed = 0;
    if (p->state != HANIM_POWER && (p->z > 0 || p->vz)) {
        p->z += p->vz >> 2;
        p->vz -= thrown ? 1 : 2;
        if (p->z <= 0) { p->z = 0; p->vz = 0; landed = 1; if (thrown) { p->vx = 0; sfx_play(SFX_FALL, 3); } }
    }
    int loop = (p->state == HANIM_IDLE || p->state == HANIM_WALK || (p->state == HANIM_POWER && p->hero_id == HERO_WOLVERINE));
    int ended = anim_step(ad, &p->anim_idx, &p->anim_timer, loop);

    switch (p->state) {
        case HANIM_KNOCKDOWN:
            if (ended && p->z == 0 && ++p->state_timer > 26) {
                if (p->hp > 0) player_set_state(p, HANIM_GETUP);
                else if (p->lives > 1) {
                    p->lives--;
                    p->hp = p->max_hp;
                    combat_least_powers(i);
                    player_set_state(p, HANIM_GETUP);
                    sfx_play(SFX_VOX_NAME + p->hero_id, 6);
                    p->invuln_timer = 120;
                } else { p->lives = 0; p->active = 0; return; }
            }
            break;
        case HANIM_GETUP:
            if (ended) { player_set_state(p, HANIM_IDLE); if (p->invuln_timer < 16) p->invuln_timer = 16; }
            break;
        case HANIM_HURT:
            if (ended) player_set_state(p, HANIM_IDLE);
            break;
        case HANIM_POWER:
            if (!p->hit_done && p->anim_idx >= ad->hit) { p->hit_done = 1; power_release(i); }
            if (p->hit_done && p->hero_id == HERO_NIGHTCRAWLER && p->state_timer == 20) {
                /* reappears on the other side of the nearest enemy, or simply ahead */
                p->x += p->facing_left ? -72 : 72;
            }
            if (++p->state_timer > 44 && (ended || loop)) player_set_state(p, p->z > 0 ? HANIM_JUMP : HANIM_IDLE);
            break;
        case HANIM_ATK1: case HANIM_ATK2: case HANIM_ATK3: {
            int step = p->state - HANIM_ATK1;
            if (trig & BTN_B) p->atk_buf = 1;
            if ((trig & BTN_A) && power_start(i)) break;
            if (!p->hit_done && p->anim_idx >= ad->hit) {
                p->hit_done = 1;
                check_melee_hit(i, st->reach, step == 2 ? 3 : 1, step == 2 ? 8 : 1);
            }
            if (ended) {
                if (p->atk_buf && step < 2) {
                    player_set_state(p, (uint8_t)(p->state + 1));
                    p->x += p->facing_left ? -3 : 3;
                    /* the last blow comes with a shout */
                    if (step == 1) sfx_play(is_woman(p) ? SFX_SHOUT_F : SFX_SHOUT_M, 3);
                    else sfx_play(HERO_SWING_SFX[p->hero_id][1], 2);
                } else player_set_state(p, HANIM_IDLE);
                p->atk_buf = 0;
            }
            break;
        }
        case HANIM_JUMP: case HANIM_JUMPKICK:
            if (pad & BTN_LEFT)  { p->x -= st->speed_x; if (p->state == HANIM_JUMP) p->facing_left = 1; }
            if (pad & BTN_RIGHT) { p->x += st->speed_x; if (p->state == HANIM_JUMP) p->facing_left = 0; }
            if (pad & BTN_UP)    p->y -= 1;
            if (pad & BTN_DOWN)  p->y += 1;
            if ((trig & BTN_A) && power_start(i)) { p->z = 0; break; }
            if (p->state == HANIM_JUMP && (trig & BTN_B)) { player_set_state(p, HANIM_JUMPKICK); sfx_play(HERO_SWING_SFX[p->hero_id][3], 2); }
            if (p->state == HANIM_JUMPKICK && !p->hit_done) p->hit_done = (uint8_t)check_melee_hit(i, st->reach, 1, 8);
            if (landed) player_set_state(p, HANIM_IDLE);
            break;
        default: {
            if ((trig & BTN_A) && power_start(i)) break;
            if (trig & BTN_B) { player_set_state(p, HANIM_ATK1); p->atk_buf = 0; sfx_play(HERO_SWING_SFX[p->hero_id][0], 2); break; }
            if (trig & BTN_C) { p->vz = 27; p->z = 2; player_set_state(p, HANIM_JUMP); break; }
            int moved = 0;
            if (pad & BTN_LEFT)  { p->x -= st->speed_x; p->facing_left = 1; moved = 1; }
            if (pad & BTN_RIGHT) { p->x += st->speed_x; p->facing_left = 0; moved = 1; }
            if (pad & BTN_UP)    { p->y -= st->speed_y; moved = 1; }
            if (pad & BTN_DOWN)  { p->y += st->speed_y; moved = 1; }
            if (moved != (p->state == HANIM_WALK)) player_set_state(p, moved ? HANIM_WALK : HANIM_IDLE);
        }
    }
    keep_on_screen(p);
    p->cur_fid = HERO_ANIM_TABLE[p->hero_id][p->state].start_fid + p->anim_idx;
}

void combat_update_players(void) {
    /* Anyone may join or come back with START while the other one plays */
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (g_players[i].active || !((i ? g_game.pad2_trig : g_game.pad1_trig) & BTN_START)) continue;
        uint8_t h = g_players[i].max_hp ? g_players[i].hero_id : (uint8_t)((g_players[1 - i].hero_id + 1) % HERO_COUNT);
        combat_init_player(i, h, g_game.cam_x + 70, 184);
        someone_joined(i);
        sfx_play(SFX_VOX_NAME + h, 7);
        if (i) g_game.pad2_trig = 0; else g_game.pad1_trig = 0;
    }
    for (int i = 0; i < MAX_PLAYERS; i++) if (g_players[i].active) player_update(i);

    /* The camera follows whoever is furthest ahead, but never leaves the other one behind */
    int16_t lead = -1, last = 32767;
    for (int i = 0; i < MAX_PLAYERS; i++) if (g_players[i].active) {
        if (g_players[i].x > lead) lead = g_players[i].x;
        if (g_players[i].x < last) last = g_players[i].x;
    }
    int16_t cam = lead - 150;
    if (cam > last - 24) cam = last - 24;
    if (cam > g_game.cam_lock_x) cam = g_game.cam_lock_x;
    if (cam > g_game.cam_x + 4) cam = g_game.cam_x + 4;
    if (cam > g_game.cam_x) g_game.cam_x = cam;
}

void combat_update_fx(void) {
    for (int i = 0; i < MAX_FX; i++) {
        FxObj *f = &g_fx[i];
        if (!f->active) continue;
        f->x += f->vx;
        f->y += f->vy;
        if (f->kind == FXK_POWER || f->kind == FXK_SHOT || f->kind == FXK_EXPLODE) {
            const AnimDef *ad = &FX_ANIM_TABLE[g_game.cast][f->fx_id];
            int end = anim_step(ad, &f->anim_idx, &f->anim_timer, f->kind != FXK_EXPLODE && f->fx_id != FX_COLOSSUS && f->fx_id != FX_DAZZLER);
            f->cur_fid = ad->start_fid + f->anim_idx;
            if (end && f->kind == FXK_EXPLODE) { f->active = 0; continue; }
        }
        if (f->kind == FXK_SHOT) {
            int16_t sx = f->x - g_game.cam_x;
            if (sx < -40 || sx > 360) { f->active = 0; continue; }
            for (int p = 0; p < MAX_PLAYERS; p++) {
                Player *pl = &g_players[p];
                if (!pl->active || pl->z > 34 || pl->invuln_timer) continue;
                int16_t dx = pl->x - f->x, dy = pl->y - f->y;
                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                if (dx < 18 && dy < 12) {
                    combat_damage_player(p, f->dmg, f->guard, (f->vx >= 0) ? 1 : -1);
                    f->active = 0;
                    break;
                }
            }
        } else if (f->kind == FXK_ORB || f->kind == FXK_HEALTH) {
            for (int p = 0; p < MAX_PLAYERS; p++) {
                Player *pl = &g_players[p];
                if (!pl->active || pl->hp <= 0) continue;
                /* left lying while nobody needs it */
                if (f->kind == FXK_ORB ? pl->powers >= MAX_POWERS : pl->hp >= pl->max_hp) continue;
                int16_t dx = pl->x - f->x, dy = pl->y - f->y;
                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                if (dx < 24 && dy < 14) {
                    if (f->kind == FXK_ORB) pl->powers++; else pl->hp = pl->max_hp;
                    sfx_play(f->kind == FXK_ORB ? SFX_ORB : SFX_HEAL, 6);
                    f->active = 0;
                    break;
                }
            }
        }
        if (f->timer) f->timer--; else f->active = 0;
    }
}
