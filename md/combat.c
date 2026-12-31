/* The players: moves, combos, mutant powers; effects, shots and pickups; the camera */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

/* ---- what the heroes can do, measured in the arcade with tools/arcade68k.c. All six walk and jump alike; their blows differ.
 * Times in pictures (1/60 s), distances in pixels. A blow touches whoever is between lo and hi before him, 8 lanes to either side */
#define BLOW_DEPTH 8
typedef struct { uint8_t t, len; int8_t lo, hi; } HeroBlow;     /* len 0: as long as the pictures last */
static const HeroBlow HERO_BLOWS[HERO_COUNT][7] = {             /* 0, 1, 2, 3, 6, 7, back */
    /* Cyclops      */ { { 6, 16, -6, 60 }, { 6, 16, -6, 42 }, { 6, 0, -2, 66 }, { 6, 0, 4, 66 }, { 6, 0, 4, 66 }, { 6, 0, 4, 66 }, { 4, 24, -60, -6 } },
    /* Colossus     */ { { 4, 10, 0, 60 }, { 8, 18, -12, 72 }, { 6, 16, 0, 66 }, { 10, 22, 6, 72 }, { 10, 22, 6, 72 }, { 10, 22, 6, 72 }, { 10, 24, -60, -12 } },
    /* Wolverine    */ { { 6, 14, 6, 66 }, { 8, 18, 6, 66 }, { 8, 18, 0, 78 }, { 6, 18, 12, 78 }, { 8, 30, -6, 84 }, { 6, 18, 12, 78 }, { 6, 22, -60, -12 } },
    /* Storm        */ { { 6, 16, -6, 78 }, { 6, 16, -6, 78 }, { 6, 16, -6, 78 }, { 6, 16, 0, 96 }, { 8, 30, 12, 96 }, { 6, 16, 0, 96 }, { 10, 24, -60, -6 } },
    /* Nightcrawler */ { { 6, 14, -6, 72 }, { 8, 16, 0, 66 }, { 8, 16, -6, 66 }, { 8, 18, -6, 60 }, { 6, 16, -6, 60 }, { 8, 18, 0, 72 }, { 10, 24, -54, -12 } },
    /* Dazzler      */ { { 6, 16, -6, 78 }, { 6, 16, -6, 78 }, { 6, 18, 6, 78 }, { 6, 16, 0, 78 }, { 8, 20, 6, 78 }, { 6, 16, 0, 78 }, { 10, 24, -60, -12 } },
};
/* the flying kick; whoever is late = 1 still touches somebody on the way down */
static const struct { uint8_t t, late; int8_t lo, hi; } HERO_FLY[HERO_COUNT] = {
    { 4, 0, -4, 72 }, { 8, 1, -8, 66 }, { 6, 1, -4, 68 }, { 4, 0, -4, 62 }, { 8, 0, 8, 62 }, { 8, 0, 8, 72 },
};
#define FLY_LEN 39
#define JUMP_LEN 32
#define PRESSED 12              /* so long the button counts as just pushed */
static const uint8_t JUMP_Z[12] = { 0, 16, 24, 35, 39, 41, 41, 35, 29, 14, 4, 0 };                  /* every third picture */
static const uint8_t FLY_Z[15]  = { 0, 13, 24, 43, 50, 59, 62, 62, 60, 52, 45, 28, 17, 0, 0 };
/* a Sentinel close in front may be thrown instead: where he is held until when, and how readily (of 256). Dazzler hardly ever does */
static const struct { uint8_t until, len, x, z, chance; } HERO_THROW[HERO_COUNT] = {
    { 20, 30, 48, 64, 97 }, { 44, 48, 24, 0, 80 }, { 28, 38, 48, 64, 97 }, { 24, 38, 48, 64, 97 }, { 22, 42, 48, 40, 97 }, { 0, 0, 0, 0, 0 },
};
static const uint8_t BACK_CHANCE[HERO_COUNT] = { 145, 145, 160, 160, 160, 160 };
static const uint8_t POWER_LEN[HERO_COUNT] = { 22, 68, 50, 26, 84, 34 };

static uint16_t seed = 0x5EED;
static uint8_t rnd(void) {
    seed = (uint16_t)((seed >> 1) ^ ((seed & 1) ? 0xB400 : 0));
    return (uint8_t)(seed ^ (g_game.frame >> 1));
}

/* The arcade's way of counting: a blow takes something from the guard, and only when that is used up its owner goes down and
 * the blow shortens his bar. Heroes: bar 10, guard 3, all six alike. Against a boss the heroes' blows are worth more,
 * depending on the stage and on how many play. Each pair: bar, guard. Row 8 is the White Queen. */
#define HERO_BAR 10
#define HERO_GUARD 3
static const uint8_t BOSS_BLOW[9][2][2] = {
    { { 24, 16 }, { 20, 16 } }, { { 32, 16 }, { 26, 16 } }, { { 22, 16 }, { 22, 16 } }, { { 22, 16 }, { 22, 16 } }, { { 20, 16 }, { 20, 16 } },
    { { 28, 16 }, { 28, 16 } }, { { 28, 16 }, { 28, 16 } }, { { 16, 16 }, { 14, 16 } }, { { 28, 16 }, { 28, 16 } },
};
/* a flying kick, and a kick at someone behind */
static const uint8_t BOSS_FLY[9][2][2] = {
    { { 6, 48 }, { 5, 48 } }, { { 15, 16 }, { 14, 16 } }, { { 14, 16 }, { 12, 16 } }, { { 13, 16 }, { 12, 16 } }, { { 12, 16 }, { 12, 16 } },
    { { 16, 16 }, { 16, 16 } }, { { 16, 16 }, { 16, 16 } }, { { 8, 16 }, { 8, 16 } }, { { 20, 16 }, { 20, 16 } },
};
static const uint8_t BOSS_BACK[2] = { 6, 48 };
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

static const AnimDef *pictures(const Player *p) {
    uint8_t a = p->state;
    if (p->behind) a = a == HANIM_KNOCKDOWN ? HANIM_BACKDOWN : a == HANIM_GETUP ? HANIM_BACKUP : a;
    return &HERO_ANIM_TABLE[p->hero_id][a];
}

static void player_set_state(Player *p, uint8_t st) {
    p->state = st;
    const AnimDef *ad = pictures(p);
    p->anim_idx = 0;
    p->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    p->state_timer = 0;
    p->hit_done = 0;
    p->connected = 0;
    p->cur_fid = ad->start_fid;
}

/* ---- where one can stand: the arcade's own floor maps (tools/convert_floor.py). For every 8 pixels the first and the last lane;
 * first > last = nowhere. The stage begins and ends with its first and last column */
static const uint8_t *floor_at(int16_t x) {
    const uint16_t *at = (const uint16_t *)STAGE_FLOOR_ADDR;
    int16_t last = (int16_t)(g_game.stage_wA_tiles - 1), c = (int16_t)(x >> 3);
    if (c < 0) c = 0;
    if (c > last) c = last;
    return (const uint8_t *)(at + 8) + at[g_game.stage] + c * 2;
}

int on_floor(int16_t x, int16_t y) {
    const uint8_t *f = floor_at(x);
    return y >= f[0] && y <= f[1];
}

/* the first place from x on where one can stand in this lane */
int16_t floor_from(int16_t x, int16_t y) {
    for (int i = 0; i < 40 && !on_floor(x, y); i++) x += 8;
    return x;
}

/* whoever is inside something is moved out of it sideways, no jump */
void lane_clamp(int16_t x, int16_t *y) {
    const uint8_t *f = floor_at(x);
    if (*y < LANE_Y_MIN) *y = LANE_Y_MIN;
    if (*y > LANE_Y_MAX) *y = LANE_Y_MAX;
    if (f[0] > f[1]) return;
    if (*y < f[0]) *y = (*y + 4 > f[0]) ? f[0] : *y + 4;
    if (*y > f[1]) *y = (*y - 4 < f[1]) ? f[1] : *y - 4;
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
    p->pressed = 255;
    p->fx = p->fy = 0;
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
    e->mx = e->my = 0;                          /* he no longer goes where he was going */
}

/* the sound of a blow that lands depends on the hero and the move, as in the arcade */
static uint8_t blow_sfx(int p_idx) {
    const Player *p = &g_players[p_idx & 1];
    uint8_t m = (p->state == HANIM_FLY) ? 9 : (p->state >= HANIM_BLOW0 && p->state <= HANIM_THROW) ? (uint8_t)(p->state - HANIM_BLOW0) : 0;
    return HERO_HIT_SFX[p->hero_id][m];
}

static int is_woman(const Player *p) { return p->hero_id == HERO_STORM || p->hero_id == HERO_DAZZLER; }

void combat_damage_enemy(int e_idx, int p_idx, uint8_t bar, uint8_t guard, int dir) {
    Enemy *e = &g_enemies[e_idx];
    if (!e->active || !e->inside || e->held || e->state == EANIM_DOWN || e->state == EANIM_GETUP) return;
    e->enter = 0;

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
    if (!p->active || p->invuln_timer || p->safe_timer || p->state == HANIM_POWER || p->state == HANIM_THROW || p->state == HANIM_KNOCKDOWN ||
        p->state == HANIM_GETUP || p->state == HANIM_VICTORY) return;

    int front = p->facing_left == (dir > 0);
    p->pressed = 255;
    spark(p->x, p->y + 1, 48);
    if (guard >= p->guard || p->z > 0) {        /* in the air anything brings him down */
        p->guard = HERO_GUARD;
        p->hp -= bar;
        p->behind = (uint8_t)!front;            /* and falls on his face */
        if (p->hp < 0) p->hp = 0;
        player_set_state(p, HANIM_KNOCKDOWN);
        p->vz = front ? 19 : 12;                /* thrown 100 pixels back; hit from behind, not so far */
        p->vx = (int16_t)(dir * 5);             /* halves of a pixel while he is in the air */
        g_game.screen_shake = 6;
        if (p->hp) sfx_play(is_woman(p) ? SFX_HURT_F : SFX_HURT_M, 5);
        else       sfx_play(is_woman(p) ? SFX_DIE_F : SFX_DIE_M, 7);
    } else {
        p->facing_left = (dir > 0);
        p->guard -= guard;
        player_set_state(p, HANIM_HURT);
        p->safe_timer = 15;
        p->vx = (int16_t)(dir * 2);
        sfx_play(SFX_HIT, 4);
    }
}

/* What a hero's blow is worth to a soldier: the first two of a combo 1 of the guard, the last ends it and takes 3 of the bar;
 * a kick from the air or backwards ends it too, but takes only 1. Bosses have their own tables */
enum { HIT_BLOW = 0, HIT_LAST, HIT_FLY, HIT_BACK };
static int check_melee_hit(int p_idx, int16_t lo, int16_t hi, int what) {
    Player *p = &g_players[p_idx];
    int hit = 0, two = players_in() > 1;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g_enemies[i];
        if (!e->active || !e->inside || e->held || e->state == EANIM_DOWN || e->state == EANIM_GETUP) continue;
        int16_t dx = p->facing_left ? p->x - e->x : e->x - p->x, dy = e->y - p->y, more = e->is_boss ? 10 : 0;     /* bosses are wide */
        if (dy < -BLOW_DEPTH || dy > BLOW_DEPTH || dx < lo - more || dx > hi + more) continue;
        const uint8_t *b = what == HIT_BACK ? BOSS_BACK : what == HIT_FLY ? BOSS_FLY[boss_row(e)][two] : BOSS_BLOW[boss_row(e)][two];
        int dir = (p->facing_left != (what == HIT_BACK)) ? -1 : 1;
        if (e->is_boss) combat_damage_enemy(i, p_idx, b[0], b[1], dir);
        else combat_damage_enemy(i, p_idx, what == HIT_LAST ? 3 : 1, what == HIT_BLOW ? 1 : 8, dir);
        hit = 1;
    }
    return hit;
}

/* Someone on the ground can be trodden on for as long as one likes: every second time costs him one of the bar */
static void stomp(int p_idx, Enemy *e) {
    if (!e->active || e->state != EANIM_DOWN || e->hp <= 0) return;
    spark(e->x, e->y + 1, 12);
    sfx_play(blow_sfx(p_idx), 3);
    add_score(p_idx, 100);
    e->flash_timer = 7;
    e->ai_timer = 1;                            /* and he stays there */
    if (e->guard > 2) { e->guard -= 2; return; }
    e->guard = e->full_guard;
    if (--e->hp <= 0) { e->hp = 0; e->ai_timer = 0; add_score(p_idx, 500); }
}

/* the end of a Sentinel who was thrown */
static void let_go(int p_idx, Enemy *e, int dir, int16_t vz) {
    uint8_t p_left = g_players[p_idx].facing_left;      /* backwards over his head */
    e->held = 0;
    e->facing_left = p_left != 0 ? 0 : 1;
    enemy_state(e, EANIM_DOWN);
    e->hp = 0;
    e->vx = (int16_t)(dir * 8);                 /* halves of a pixel */
    e->vz = vz;
    e->tossed = (dir > 0) == p_left;
    g_game.screen_shake = 6;
    sfx_play(blow_sfx(p_idx), 4);
    add_score(p_idx, 600);
    if (e->item) spawn_fx(e->item == 1 ? FXK_HEALTH : FXK_ORB, FX_EXPLODE, 2, e->x, e->y, 0, 0, 0, 0, 224, 0);
}

/* ---- mutant powers: when none is left, one costs 3 of the 10 parts of the health bar, and takes at least 4 */
static int power_start(int i) {
    Player *p = &g_players[i];
    if (p->powers) p->powers--;
    else if (p->hp >= 4) p->hp -= 3;
    else return 0;
    player_set_state(p, HANIM_POWER);
    p->vz = 0; p->vx = 0;
    p->invuln_timer = (uint8_t)(POWER_LEN[p->hero_id] + 6);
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
            spawn_fx(FXK_POWER, FX_OPTIC, o, p->x + dir * 14, p->y, 69, 0, 0, dmg, 18, l);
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
static void keep_on_screen(Player *p, int16_t was_x, int16_t was_y) {
    if (p->y < LANE_Y_MIN) p->y = LANE_Y_MIN;
    if (p->y > LANE_Y_MAX) p->y = LANE_Y_MAX;
    /* walls: he stops there, or goes along them when the pad is held at an angle */
    if (!on_floor(p->x, p->y) && on_floor(was_x, was_y)) {
        if (on_floor(p->x, was_y)) p->y = was_y;
        else if (on_floor(was_x, p->y)) p->x = was_x;
        else { p->x = was_x; p->y = was_y; }
    }
    if (p->x < g_game.cam_x + 20)  p->x = g_game.cam_x + 20;
    if (p->x > g_game.cam_x + 300) p->x = g_game.cam_x + 300;
    lane_clamp(p->x, &p->y);
}

/* They dive into the stage from the left: g_game.entrance pictures are left */
void combat_entrance(void) {
    uint8_t n = g_game.entrance;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        if (n && p->state != HANIM_FLY) player_set_state(p, HANIM_FLY);
        p->x = g_game.start_x + i * 24 - n * 5;
        p->z = n * 4 > 8 ? n * 4 - 8 : 0;
        if (!n) player_set_state(p, HANIM_IDLE);
        else anim_step(&HERO_ANIM_TABLE[p->hero_id][HANIM_FLY], &p->anim_idx, &p->anim_timer, 0);
        p->cur_fid = HERO_ANIM_TABLE[p->hero_id][p->state].start_fid + p->anim_idx;
    }
}

/* The end of the first stage: to the back and out to the right */
void combat_walk_out(void) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        int16_t to = LANE_Y_MIN + 12 + i * 10;
        if (p->state != HANIM_WALK) player_set_state(p, HANIM_WALK);
        p->facing_left = 0;
        p->invuln_timer = 0;
        if (p->y > to + 1) p->y -= 2; else if (p->y < to) p->y++;
        if (p->x < g_game.cam_x + 380 && (p->y <= to + 1 || (g_game.frame & 1))) p->x += 3;
        anim_step(&HERO_ANIM_TABLE[p->hero_id][HANIM_WALK], &p->anim_idx, &p->anim_timer, 1);
        p->cur_fid = HERO_ANIM_TABLE[p->hero_id][HANIM_WALK].start_fid + p->anim_idx;
    }
}

void combat_animate_players(uint8_t pose) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!p->active) continue;
        const AnimDef *ad = &HERO_ANIM_TABLE[p->hero_id][p->state];
        if (p->z > 0 || p->vz) {        /* land first */
            p->z += p->vz >> 2; p->vz -= 2;
            if (p->z <= 0) { p->z = 0; p->vz = 0; player_set_state(p, pose); }
        } else if (p->state != pose) player_set_state(p, pose);
        else anim_step(ad, &p->anim_idx, &p->anim_timer, 1);
        p->invuln_timer = 0;
        p->cur_fid = HERO_ANIM_TABLE[p->hero_id][p->state].start_fid + p->anim_idx;
    }
}

/* quarters of a pixel */
static void step_by(Player *p, int dx, int dy) {
    int v = p->fx + dx;
    p->x += v >> 2; p->fx = (uint8_t)(v & 3);
    v = p->fy + dy;
    p->y += v >> 2; p->fy = (uint8_t)(v & 3);
}

/* a height between two entries of a table that has one for every third picture */
static int16_t height(const uint8_t *z, uint8_t t) {
    uint8_t i = 0;
    while (t >= 3) { t -= 3; i++; }
    int16_t d = (int16_t)(z[i + 1] - z[i]);
    return (int16_t)(z[i] + (t ? (d * t * 85) >> 8 : 0));
}

static int shout(const Player *p) { return is_woman(p) ? SFX_SHOUT_F : SFX_SHOUT_M; }

/* The attack button. What it does depends on who is near, in the arcade's order: tread on someone lying at his feet, throw a
 * Sentinel, kick backwards at someone behind, or begin a combo whose three blows are picked by distance and chance, or by the
 * pad when it is held at an angle */
static void begin_attack(int i, uint16_t pad) {
    Player *p = &g_players[i];
    int16_t front = 113, back = 64;
    int near = -1, h = p->hero_id;
    p->pressed = 255;
    p->combo_step = 0;
    for (int k = 0; k < MAX_ENEMIES; k++) {
        Enemy *e = &g_enemies[k];
        if (!e->active || e->hp <= 0 || !e->inside || e->held) continue;
        int16_t dx = p->facing_left ? p->x - e->x : e->x - p->x, dy = e->y - p->y;
        if (e->state == EANIM_DOWN) {
            if (e->type <= EN_ALLIGATOR && e->z == 0 && e->ai_timer && dx >= -32 && dx <= 32 && dy >= -16 && dy <= 16) {
                p->facing_left = (e->x < p->x);
                p->victim = (uint8_t)k;
                player_set_state(p, HANIM_STOMP);
                sfx_play(HERO_SWING_SFX[h][7], 2);
                return;
            }
            continue;
        }
        if (e->state == EANIM_GETUP || dy < -BLOW_DEPTH || dy > BLOW_DEPTH || e->z > 32) continue;
        if (dx >= 0) { if (dx < front) { front = dx; near = k; } }
        else if (-dx < back) back = (int16_t)-dx;
    }
    uint8_t luck = rnd();
    if (near >= 0 && front <= 48 && luck < HERO_THROW[h].chance && g_enemies[near].type == EN_SENTINEL && g_enemies[near].state != EANIM_HURT &&
        g_enemies[near].z == 0) {
        p->victim = (uint8_t)near;
        g_enemies[near].held = 2;
        player_set_state(p, HANIM_THROW);
        sfx_play((uint8_t)shout(p), 3);
        return;
    }
    if (back < 64 && luck < BACK_CHANCE[h]) {
        player_set_state(p, HANIM_BACK);
        p->combo_step = 3;
        sfx_play(HERO_SWING_SFX[h][6], 2);
        return;
    }
    const uint8_t *s = HERO_SERIES[h][0];
    if ((pad & (BTN_LEFT | BTN_RIGHT)) && (pad & (BTN_UP | BTN_DOWN))) s = HERO_SLANT[h][(pad & BTN_UP) ? 0 : 1];
    else if (near >= 0) s = HERO_SERIES[h][HERO_DIST[h][front >> 2] + (rnd() & 3)];
    p->series[0] = s[0]; p->series[1] = s[1]; p->series[2] = s[2];
    player_set_state(p, s[0]);
    sfx_play(HERO_SWING_SFX[h][s[0] - HANIM_BLOW0], 2);
}

static void fly(Player *p) {
    p->base_z = (uint8_t)p->z;
    player_set_state(p, HANIM_FLY);
    sfx_play(HERO_SWING_SFX[p->hero_id][9], 2);
    sfx_play((uint8_t)shout(p), 3);
}

static void player_update(int i) {
    Player *p = &g_players[i];
    uint16_t pad  = i ? g_game.pad2 : g_game.pad1;
    uint16_t trig = i ? g_game.pad2_trig : g_game.pad1_trig;
    const AnimDef *ad = pictures(p);
    int16_t was_x = p->x, was_y = p->y;

    if (p->invuln_timer) p->invuln_timer--;
    if (p->safe_timer) p->safe_timer--;
    if (trig & BTN_B) p->pressed = 0; else if (p->pressed < 255) p->pressed++;
    int thrown = p->state == HANIM_KNOCKDOWN && (p->z > 0 || p->vz > 0);
    if (thrown) {
        p->x += (p->vx + (int)(g_game.frame & 1)) >> 1;
        p->z += p->vz >> 2;
        p->vz--;
        if (p->z <= 0) { p->z = 0; p->vz = 0; p->vx = 0; sfx_play(SFX_FALL, 3); }
    } else if (p->vx) {
        p->x += p->vx;
        p->vx += (p->vx > 0) ? -1 : 1;
    }
    int loop = p->state == HANIM_IDLE || p->state == HANIM_WALK || p->state == HANIM_WALKUP ||
               (p->state == HANIM_POWER && (p->hero_id == HERO_WOLVERINE || p->hero_id == HERO_COLOSSUS));
    int ended = anim_step(ad, &p->anim_idx, &p->anim_timer, loop);
    if (p->state != HANIM_IDLE && p->state_timer < 255) p->state_timer++;
    uint8_t t = p->state_timer;

    switch (p->state) {
        case HANIM_KNOCKDOWN:
            if (p->z <= 0 && t >= (p->behind ? 78 : 102)) {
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
            if (p->z > 0) { p->z -= 3; if (p->z < 0) p->z = 0; }
            if (!p->hit_done && p->anim_idx >= ad->hit) { p->hit_done = 1; power_release(i); }
            if (p->hero_id == HERO_NIGHTCRAWLER && t == 30) {
                /* reappears on the other side of the nearest enemy, or simply ahead */
                p->x += p->facing_left ? -72 : 72;
            }
            if (t >= POWER_LEN[p->hero_id] && p->hit_done && p->z == 0) player_set_state(p, HANIM_IDLE);
            break;
        case HANIM_BLOW0: case HANIM_BLOW1: case HANIM_BLOW2: case HANIM_BLOW3: case HANIM_BLOW6: case HANIM_BLOW7: case HANIM_BACK: {
            const HeroBlow *b = &HERO_BLOWS[p->hero_id][p->state - HANIM_BLOW0];
            if ((trig & BTN_A) && power_start(i)) break;
            if (!p->connected && t >= b->t && t < b->t + 4) {
                p->connected = (uint8_t)check_melee_hit(i, b->lo, b->hi, p->combo_step == 3 ? HIT_BACK : p->combo_step == 2 ? HIT_LAST : HIT_BLOW);
            }
            /* Cyclops ends some combos with a kick all the way round */
            if (p->state == HANIM_BACK && p->combo_step == 2 && t == 14) check_melee_hit(i, 6, 66, HIT_LAST);
            if (b->len ? t < b->len : !ended) break;
            if (p->pressed > PRESSED) { player_set_state(p, HANIM_IDLE); break; }
            if (pad & BTN_LEFT) p->facing_left = 1; else if (pad & BTN_RIGHT) p->facing_left = 0;
            if (p->connected && p->combo_step < 2) {
                uint8_t next = p->series[++p->combo_step];
                p->pressed = 255;
                player_set_state(p, next);
                /* the last blow comes with a shout */
                if (p->combo_step == 2) sfx_play((uint8_t)shout(p), 3);
                else sfx_play(HERO_SWING_SFX[p->hero_id][next - HANIM_BLOW0], 2);
            } else begin_attack(i, pad);
            break;
        }
        case HANIM_STOMP:
            if (t == 8) stomp(i, &g_enemies[p->victim]);
            if (!ended) break;
            if (p->pressed <= PRESSED) begin_attack(i, pad); else player_set_state(p, HANIM_IDLE);
            break;
        case HANIM_THROW: {
            Enemy *e = &g_enemies[p->victim];
            int dir = p->facing_left ? -1 : 1, h = p->hero_id;
            if (t <= HERO_THROW[h].until) {
                e->held = 2;
                e->x = (int16_t)(p->x + dir * HERO_THROW[h].x);
                e->y = (int16_t)(p->y - 1);
                e->z = HERO_THROW[h].z;
                e->facing_left = !p->facing_left;
                e->cur_fid = ENEMY_ANIM_TABLE[g_game.cast][e->role][h == HERO_COLOSSUS ? EANIM_HURT : EANIM_HELD].start_fid;
                if (t == HERO_THROW[h].until) {
                    if (h == HERO_COLOSSUS) let_go(i, e, dir, 6);
                    else { e->x = (int16_t)(p->x - dir * 28); let_go(i, e, -dir, 11); }
                }
            }
            if (t >= HERO_THROW[h].len) {
                if (h != HERO_COLOSSUS) p->facing_left ^= 1;
                player_set_state(p, HANIM_IDLE);
            }
            break;
        }
        case HANIM_JUMP:
            step_by(p, p->go * 9, 0);
            p->z = height(JUMP_Z, t);
            if ((trig & BTN_A) && power_start(i)) break;
            if (trig & BTN_B) { fly(p); break; }
            if (t >= JUMP_LEN) { p->z = 0; player_set_state(p, HANIM_IDLE); }
            break;
        case HANIM_FLY:
            step_by(p, p->facing_left ? -9 : 9, 0);
            p->z = (int16_t)(height(FLY_Z, t) + ((p->base_z * (FLY_LEN - t) * 7) >> 8));
            if (!p->connected && t >= HERO_FLY[p->hero_id].t && (t < HERO_FLY[p->hero_id].t + 5 || (HERO_FLY[p->hero_id].late && t > 20 && p->z < 48)))
                p->connected = (uint8_t)check_melee_hit(i, HERO_FLY[p->hero_id].lo, HERO_FLY[p->hero_id].hi, HIT_FLY);
            if (t >= FLY_LEN) { p->z = 0; player_set_state(p, HANIM_IDLE); }
            break;
        default: {
            int x = (pad & BTN_LEFT) ? -1 : (pad & BTN_RIGHT) ? 1 : 0, y = (pad & BTN_UP) ? -1 : (pad & BTN_DOWN) ? 1 : 0;
            if ((trig & BTN_A) && power_start(i)) break;
            if (x) p->facing_left = (x < 0);
            if (trig & BTN_C) {         /* the direction can't be changed in the air */
                p->go = (int8_t)x;
                player_set_state(p, HANIM_JUMP);
                if (trig & BTN_B) fly(p);
                break;
            }
            if (trig & BTN_B) { begin_attack(i, pad); break; }
            if (x && y) step_by(p, x * 7, y * 6); else step_by(p, x * 9, y * 7);
            uint8_t want = (x || y) ? ((y < 0 && !x) ? HANIM_WALKUP : HANIM_WALK) : HANIM_IDLE;
            if (want != p->state) player_set_state(p, want);
        }
    }
    keep_on_screen(p, was_x, was_y);
    p->cur_fid = pictures(p)->start_fid + p->anim_idx;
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
