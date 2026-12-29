/* Waves of enemies along the stage, how they fight, and the eight bosses */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

#define NO_SHOT 255
#define BOSS_CAST 3      /* a boss's cast = this + his type (see GROUPS in tools/convert_sprites.py) */
/* melee: damage, reach; second attack: a shot (picture, height of the muzzle, damage) or a heavy blow with its reach */
typedef struct { uint8_t speed, dmg, reach, shot, muzzle, dmg2, reach2, metal; } EnemyDef;

static const EnemyDef DEFS[EN_TYPE_COUNT] = {
    /* SENTINEL   */ { 1, 10, 50, FX_LASER,    58,  9,   0, 1 },
    /* HEAVY      */ { 1, 12, 58, FX_LASER,    46, 12,   0, 1 },
    /* ALLIGATOR  */ { 2, 11, 46, NO_SHOT,      0, 15,  60, 0 },
    /* HOVER      */ { 2, 10, 48, FX_LASER,    46, 10,   0, 1 },
    /* PYRO       */ { 2, 14, 56, FX_FIREBALL, 52, 18,   0, 0 },
    /* BLOB       */ { 1, 18, 62, NO_SHOT,      0, 24,  78, 0 },
    /* WENDIGO    */ { 2, 17, 64, NO_SHOT,      0, 22,  78, 0 },
    /* NIMROD     */ { 1, 18, 62, NO_SHOT,      0, 24,  96, 1 },
    /* WHITEQUEEN */ { 2, 16, 66, FX_BOLT,     50, 18,   0, 0 },
    /* JUGGERNAUT */ { 1, 22, 62, FX_FIREBALL, 58, 24,   0, 0 },
    /* MONOLITH   */ { 2, 20, 76, FX_BOLT,     52, 20,   0, 0 },
    /* MAGNETO    */ { 2, 20, 80, FX_BOLT,     66, 20,   0, 0 },
};

static void set_state(Enemy *e, uint8_t st) {
    const AnimDef *ad = &ENEMY_ANIM_TABLE[g_game.cast][e->role][st];
    e->state = st;
    e->anim_idx = 0;
    e->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    e->cur_fid = ad->start_fid;
    e->hit_done = 0;
    e->ai_timer = 0;
}

/* soldiers: knockdowns -> points; bosses: the arcade's bar in our points */
static int16_t strength(uint8_t type, uint8_t n) {
    if (type >= EN_PYRO) return (int16_t)(n + (n >> 1) + (n >> 2));
    return (int16_t)(n < 3 ? 32 : 45 + (n - 3) * 8);
}

static int two_play(void) { return g_players[0].active && g_players[1].active; }

static void spawn_enemy(int slot, const Spawn *s) {
    Enemy *e = &g_enemies[slot];
    int boss = s->type >= EN_PYRO;
    int16_t x = s->behind ? g_game.cam_x - 40 : g_game.cam_x + (boss ? 356 : 352);
    e->active = 1;
    e->type = s->type;
    e->role = (s->type == CAST_TYPES[g_game.cast][0]) ? 0 : 1;
    e->item = s->item;
    e->inside = 0;
    e->is_boss = (uint8_t)boss;
    e->x = x; e->y = s->y; e->z = 0; e->vz = 0; e->vx = 0;
    e->facing_left = (x > g_game.cam_x + 160);
    e->max_hp = strength(s->type, s->strength);
    if (boss && two_play()) e->max_hp += e->max_hp / 2;
    e->hp = e->max_hp;
    e->hits = 0;
    e->flash_timer = 0;
    e->atk_cd = (uint8_t)(40 + slot * 22);
    lane_clamp(x, &e->y);
    set_state(e, EANIM_WALK);
    render_slot_clear(SLOT_EN0 + slot);
}

/* The camera may go as far as the next fight */
static void next_lock(void) {
    const Spawn *s = &SPAWNS[g_game.next];
    uint8_t me = two_play() ? 2 : 1;
    while (g_game.next < g_game.last && !(s->who & me)) { s++; g_game.next++; }
    if (g_game.next < g_game.last) g_game.cam_lock_x = s->cam;
}

void enemies_init_stage(uint8_t s) {
    for (int i = 0; i < MAX_ENEMIES; i++) g_enemies[i].active = 0;
    for (int i = 0; i < MAX_FX; i++) g_fx[i].active = 0;
    g_game.wave = 0;
    g_game.wave_out = 0;
    g_game.spawn_wait = 0;
    g_game.next = SPAWN_FIRST[s];
    g_game.last = SPAWN_FIRST[s + 1];
    g_game.boss_defeated = 0;
    g_game.go_arrow_timer = 0;
    next_lock();
}

static Player *nearest_player(const Enemy *e) {
    Player *t = 0;
    int16_t best = 32767;
    for (int p = 0; p < MAX_PLAYERS; p++) {
        Player *pl = &g_players[p];
        if (!pl->active) continue;
        int16_t d = pl->x - e->x;
        if (d < 0) d = -d;
        if (pl->state == HANIM_KNOCKDOWN) d += 200;
        if (d < best) { best = d; t = pl; }
    }
    return t;
}

static void strike(Enemy *e, uint8_t reach, uint8_t dmg, int launch) {
    int dir = e->facing_left ? -1 : 1;
    sfx_play(SFX_SWING, 2);
    for (int p = 0; p < MAX_PLAYERS; p++) {
        Player *pl = &g_players[p];
        if (!pl->active || pl->z > 30) continue;
        int16_t dx = (pl->x - e->x) * dir, dy = pl->y - e->y;
        if (dy < 0) dy = -dy;
        if (dx >= -12 && dx <= reach && dy <= 16) combat_damage_player(p, dmg, dir, launch);
    }
}

static void shoot(Enemy *e, const EnemyDef *d) {
    int dir = e->facing_left ? -1 : 1;
    int16_t x = e->x + dir * 40, v = (int16_t)(dir * (e->is_boss ? 5 : 4));
    spawn_fx(FXK_SHOT, d->shot, 2, x, e->y, d->muzzle, v, 0, d->dmg2, 90, e->facing_left);
    if (e->type == EN_MAGNETO) {       /* a fan of three */
        spawn_fx(FXK_SHOT, d->shot, 2, x, e->y - 8, d->muzzle, v, -1, d->dmg2, 40, e->facing_left);
        spawn_fx(FXK_SHOT, d->shot, 2, x, e->y + 8, d->muzzle, v, 1, d->dmg2, 40, e->facing_left);
    }
    sfx_play(e->type == EN_HOVER_SENT ? SFX_HOVER : e->type == EN_PYRO ? SFX_FIRE : e->type == EN_JUGGERNAUT ? SFX_ROCK :
             d->shot == FX_BOLT ? SFX_BOLT : SFX_LASER, 4);
}

static int fighters(void) {     /* how many are striking right now */
    int n = 0;
    for (int i = 0; i < MAX_ENEMIES; i++)
        if (g_enemies[i].active && (g_enemies[i].state == EANIM_MELEE || g_enemies[i].state == EANIM_RANGED)) n++;
    return n;
}

static void enemy_update(int i) {
    Enemy *e = &g_enemies[i];
    const EnemyDef *d = &DEFS[e->type];
    const AnimDef *ad = &ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state];

    if (e->flash_timer) e->flash_timer--;
    if (e->atk_cd) e->atk_cd--;
    if (e->vx) {
        e->x += e->vx;
        if ((g_game.frame & 1) || e->z == 0) e->vx += (e->vx > 0) ? -1 : 1;
    }
    if (e->z > 0 || e->vz) {
        e->z += e->vz >> 2;
        e->vz -= 2;
        if (e->z <= 0) { e->z = 0; e->vz = 0; if (e->state == EANIM_DOWN) sfx_play(SFX_FALL, 3); }
    }
    int ended = anim_step(ad, &e->anim_idx, &e->anim_timer, e->state == EANIM_IDLE || e->state == EANIM_WALK);

    switch (e->state) {
        case EANIM_DOWN:
            if (e->hp <= 0 && e->is_boss && (g_game.frame & 7) == 0 && e->ai_timer < 70) {
                spawn_fx(FXK_SPARK, FX_EXPLODE, 2, e->x + (int16_t)((g_game.frame * 13) & 63) - 32, e->y + 1,
                         (int16_t)((g_game.frame * 7) & 63), 0, 0, 0, 11, 0);
                sfx_play(SFX_EXPLODE, 6);
            }
            if (!ended && e->ai_timer == 0) break;
            if (e->z > 0) break;
            e->ai_timer++;
            if (e->hp > 0) {
                if (e->ai_timer > 24) set_state(e, EANIM_GETUP);
            } else {
                if (e->ai_timer == 1 && d->metal) {
                    spawn_fx(FXK_EXPLODE, FX_EXPLODE, 2, e->x, e->y + 1, 14, 0, 0, 0, 90, 0);
                    sfx_play(SFX_EXPLODE, 5);
                }
                if (e->ai_timer > (e->is_boss ? 60 : 12)) e->flash_timer = (uint8_t)(e->ai_timer & 3);   /* fades by flicker */
                if (e->ai_timer > (e->is_boss ? 100 : 34)) { e->active = 0; return; }
            }
            break;
        case EANIM_GETUP:
            if (ended) { set_state(e, EANIM_IDLE); e->atk_cd = 24; }
            break;
        case EANIM_HURT:
            if (ended) { set_state(e, EANIM_IDLE); if (e->atk_cd < 14) e->atk_cd = 14; }
            break;
        case EANIM_MELEE:
        case EANIM_RANGED:
            if (!e->hit_done && e->anim_idx >= ad->hit) {
                e->hit_done = 1;
                if (e->state == EANIM_MELEE) strike(e, d->reach, d->dmg, e->is_boss);
                else if (d->shot != NO_SHOT) shoot(e, d);
                else { strike(e, d->reach2, d->dmg2, 1); if (e->is_boss) g_game.screen_shake = 6; }
            }
            if (e->state == EANIM_RANGED && d->shot == NO_SHOT && !e->hit_done) e->x += e->facing_left ? -2 : 2;   /* lunge */
            if (ended) {
                set_state(e, EANIM_IDLE);
                e->atk_cd = (uint8_t)((e->is_boss ? 34 : 64) - g_game.stage * 2 + (g_game.frame & 15));
            }
            break;
        default: {
            Player *t = nearest_player(e);
            if (!t) { if (e->state != EANIM_IDLE) set_state(e, EANIM_IDLE); break; }
            int16_t dx = t->x - e->x, dy = t->y - e->y;
            int16_t adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
            int16_t sx = e->x - g_game.cam_x;
            e->facing_left = (dx < 0);

            if (e->atk_cd == 0 && e->inside && t->state != HANIM_KNOCKDOWN && t->state != HANIM_GETUP &&
                (e->is_boss || fighters() < 2)) {
                if (ady <= 12 && adx <= d->reach - 8) {
                    set_state(e, (d->shot == NO_SHOT && (g_game.frame & 3) == 0) ? EANIM_RANGED : EANIM_MELEE);
                    break;
                }
                if (ady <= 10 && adx <= (d->shot != NO_SHOT ? 230 : d->reach2 + 24) && adx > 70) { set_state(e, EANIM_RANGED); break; }
            }
            /* take a place beside the player: two on the near side, the others go round */
            int16_t stand = (int16_t)(d->reach - 14);
            if (d->shot != NO_SHOT && (i & 1)) stand = 130;             /* half of the gunners keep away */
            if (e->is_boss && d->shot != NO_SHOT && (g_game.frame & 0x100)) stand = 120;
            if (e->atk_cd > 30) stand += 26;                            /* step back between blows */
            int side = (e->x > t->x) ? 1 : -1;
            if (i == 2 || i == 3) side = (i == 2) ? -1 : 1;
            int16_t gx = t->x + side * stand, gy = t->y + ((i == 3) ? 14 : ((i == 0 && e->atk_cd) ? -12 : 0));
            if (gx < g_game.cam_x + 14)  gx = t->x + stand;
            if (gx > g_game.cam_x + 306) gx = t->x - stand;
            if (!e->inside) {       /* first onto the screen */
                if (gx < g_game.cam_x + 40)  gx = g_game.cam_x + 40;
                if (gx > g_game.cam_x + 280) gx = g_game.cam_x + 280;
            }
            int moved = 0;
            if (e->is_boss || (g_game.frame + (uint32_t)i) % 5 != 0) {
                int16_t s = d->speed;
                if (sx < 0 || sx > 320) s = 2;
                if (e->x < gx - 5) { e->x += s; moved = 1; } else if (e->x > gx + 5) { e->x -= s; moved = 1; }
                if (e->y < gy - 3) { e->y++; moved = 1; } else if (e->y > gy + 3) { e->y--; moved = 1; }
                if (moved != (e->state == EANIM_WALK)) set_state(e, moved ? EANIM_WALK : EANIM_IDLE);
            }
            if (e->type == EN_MAGNETO) e->z = (int16_t)(6 + (((g_game.frame >> 3) & 7) < 4 ? ((g_game.frame >> 3) & 3) : 3 - ((g_game.frame >> 3) & 3)));
        }
    }
    /* don't stand inside each other */
    if ((e->state == EANIM_IDLE || e->state == EANIM_WALK) && ((g_game.frame + (uint32_t)i) & 1)) {
        for (int k = 0; k < MAX_ENEMIES; k++) {
            Enemy *o = &g_enemies[k];
            if (k == i || !o->active || o->state == EANIM_DOWN) continue;
            int16_t dx = e->x - o->x, dy = e->y - o->y;
            if (dx > -30 && dx < 30 && dy > -14 && dy < 14) {
                if (dy > 0 || (dy == 0 && i > k)) e->y += 2; else e->y -= 2;
                if (dx > 0 || (dx == 0 && i > k)) e->x++; else e->x--;
            }
        }
    }
    lane_clamp(e->x, &e->y);
    int16_t sx = e->x - g_game.cam_x;
    if (sx >= 28 && sx <= 292) e->inside = 1;
    if (e->inside) {
        if (sx < 18)  e->x = g_game.cam_x + 18;
        if (sx > 302) e->x = g_game.cam_x + 302;
    }
    e->cur_fid = ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state].start_fid + e->anim_idx;
}

/* A boss fights alone and has the enemies' colours to himself. Returns 1 when he may come. */
static int boss_enter(const Spawn *s) {
    uint8_t cast = (uint8_t)(BOSS_CAST + s->type);
    for (int i = 0; i < MAX_FX; i++) if (g_fx[i].kind == FXK_SHOT || g_fx[i].kind == FXK_POWER || g_fx[i].kind == FXK_EXPLODE) g_fx[i].active = 0;
    if (g_game.cast != cast) render_cast(cast);
    spawn_enemy(4, s);
    if (g_game.stage == 7) { bgm_play(BGM_STAGE8); sfx_play(SFX_VOX_WELCOME, 10); }
    else {
        if (bgm_playing() != BGM_BOSS) bgm_play(BGM_BOSS);
        sfx_play(SFX_VOX_LAUGH, 10);
    }
    return 1;
}

void enemies_update(void) {
    int alive = 0;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (!g_enemies[i].active) continue;
        enemy_update(i);
        if (g_enemies[i].active) alive++;
    }
    if (g_game.go_arrow_timer) g_game.go_arrow_timer--;
    if (g_game.boss_defeated) return;
    if (g_game.spawn_wait) g_game.spawn_wait--;

    if (g_game.wave_out) {
        const Spawn *s = &SPAWNS[g_game.next];
        uint8_t me = two_play() ? 2 : 1;
        while (g_game.next < g_game.last && s->cam == g_game.cam_lock_x) {     /* the rest of this fight */
            if (!(s->who & me)) { s++; g_game.next++; continue; }
            if (s->type >= EN_PYRO) {
                if (alive || g_game.spawn_wait) return;
                boss_enter(s);
                g_game.next++;
                g_game.spawn_wait = 60;
                return;
            }
            if (g_game.spawn_wait) return;
            for (int i = 0; i < 4; i++) if (!g_enemies[i].active) {
                if (g_game.cast != STAGE_CAST[g_game.stage]) break;
                spawn_enemy(i, s);
                g_game.next++;
                g_game.spawn_wait = 14;
                break;
            }
            return;
        }
        if (alive) return;
        /* the fight is over: open the way to the next */
        g_game.wave++;
        g_game.wave_out = 0;
        if (g_game.next >= g_game.last) { g_game.boss_defeated = 1; return; }
        int16_t from = g_game.cam_x;
        next_lock();
        if (g_game.next >= g_game.last) { g_game.boss_defeated = 1; return; }
        if (g_game.cast != STAGE_CAST[g_game.stage] && SPAWNS[g_game.next].type < EN_PYRO) {    /* a boss halfway */
            render_cast(STAGE_CAST[g_game.stage]);
            bgm_play((uint8_t)(BGM_STAGE1 + g_game.stage));
        }
        if (g_game.cam_lock_x > from + 24) { g_game.go_arrow_timer = 250; sfx_play(SFX_SELECT, 3); }
        return;
    }
    if (g_game.cam_x < g_game.cam_lock_x) return;
    g_game.wave_out = 1;
    g_game.go_arrow_timer = 0;
}
