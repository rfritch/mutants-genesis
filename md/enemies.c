/* Enemies: who comes when, how they move and fight. All of it follows the arcade program, which was read and measured with
 * tools/arcade68k.c: every kind has a reach, a distance from which it may shoot, a speed, and a list of attacks whose
 * pictures, moments of contact, lengths and damage are in BLOWS. The arcade thinks 30 times a second; so do we, every other
 * picture for each enemy, and glide in between. */
#include <stdint.h>
#include "vdp.h"
#include "audio.h"
#include "engine.h"
#include "layout.h"

#define BOSS_CAST 3      /* a boss's cast = this + his type (see GROUPS in tools/convert_sprites.py) */
#define POSE 128         /* a wait nothing interrupts */
#define ALL 128          /* a blow that knocks down at once */

/* ---- attacks. Times in pictures (1/60 s) since the beginning of the blow */
enum { BK_HIT = 0,      /* strikes between t0 and t1 */
       BK_SHOT,         /* sends something off at t0 */
       BK_VOLLEY,       /* one after the other from t0 to t1 */
       BK_LEAP,         /* jumps so as to land on his man at t1 */
       BK_CHARGE,       /* goes forward all the while */
       BK_BREATH,       /* a flame that stands before him from t0 to t1 */
       BK_ERUPT,        /* comes out of the floor where the player stands */
       BK_BACK,         /* leaps away and leaves something that explodes at t0 */
       BK_HOP };        /* over the player to the other side */
/* again: a second and third contact so much later; v: pixels per picture */
typedef struct { uint8_t anim, kind, t0, t1, len, bar, guard, reach, again, v, fx, muzzle; } Blow;
enum { B_NONE = 0, B_SENT1, B_SENT2, B_SENT2F, B_SENT3, B_SENTGUN, B_HEAVY, B_HEAVYGUN, B_HEAVYBACK, B_GATOR, B_GATORGUN, B_HOVER,
       B_PYRO, B_PYROGUN, B_PYROKICK, B_PYROHOP, B_BLOB, B_BLOBFAR, B_WEND1, B_WEND2, B_WENDLEAP, B_NIMROD, B_NIMGUN,
       B_QUEEN, B_QUEENGUN, B_JUG, B_JUGROCK, B_MONO, B_MONOFAR, B_MONOERUPT, B_MAG1, B_MAG2, B_MAGGUN, B_MAGAIR, B_COUNT };
#define A1 EANIM_ATK1
#define A2 EANIM_ATK2
#define A3 EANIM_ATK3
#define A4 EANIM_ATK4
static const Blow BLOWS[B_COUNT] = {
    /* none        */ { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    /* SENT1       */ { A1, BK_HIT,    16,  18,  24, 2,   1,  56,  0, 0, 0, 0 },
    /* SENT2       */ { A2, BK_HIT,    12,  14,  18, 2,   1,  56,  0, 0, 0, 0 },
    /* SENT2F      */ { A2, BK_HIT,    12,  14,  18, 2,   3,  56,  0, 0, 0, 0 },
    /* SENT3       */ { A3, BK_HIT,    14,  16,  17, 2,   3,  60,  0, 0, 0, 0 },
    /* SENTGUN     */ { A4, BK_SHOT,   19,   0,  35, 2, ALL,  29,  0, 7, FX_LASER, 64 },
    /* HEAVY       */ { A1, BK_HIT,    14,  16,  27, 2, ALL,  66,  0, 0, 0, 0 },
    /* HEAVYGUN    */ { A2, BK_SHOT,   14,   0,  49, 2, ALL,  56,  0, 8, FX_LASER, 40 },
    /* HEAVYBACK   */ { A3, BK_BACK,   48,   0,  49, 1, ALL,  34,  0, 0, 0, 0 },
    /* GATOR       */ { A1, BK_LEAP,   20,  34,  51, 2, ALL,  30,  0, 0, 0, 0 },
    /* GATORGUN    */ { A2, BK_BREATH, 14,  50,  69, 2, ALL, 110,  0, 0, FX_FIREBALL, 52 },
    /* HOVER       */ { A1, BK_HIT,    14,  22,  36, 2,   1,  70,  0, 0, 0, 0 },
    /* PYRO        */ { A1, BK_BREATH, 30,  80, 123, 3, ALL, 116,  0, 0, FX_FIREBALL, 52 },
    /* PYROGUN     */ { A2, BK_SHOT,   27,   0,  49, 3, ALL,  30,  0, 8, FX_FIREBALL, 52 },
    /* PYROKICK    */ { A3, BK_CHARGE,  8,  40,  51, 3, ALL,  34,  0, 5, 0, 0 },
    /* PYROHOP     */ { A4, BK_HOP,     0,   0,  49, 0,   0,   0,  0, 0, 0, 0 },
    /* BLOB        */ { A1, BK_HIT,    12,  16,  23, 3, ALL,  66,  0, 0, 0, 0 },
    /* BLOBFAR     */ { A2, BK_HIT,    20,  22,  33, 4, ALL, 104,  0, 0, 0, 0 },
    /* WEND1       */ { A1, BK_HIT,     8,  18,  24, 2,   1,  84,  0, 0, 0, 0 },
    /* WEND2       */ { A2, BK_HIT,     2,  14,  33, 2, ALL,  84,  0, 0, 0, 0 },
    /* WENDLEAP    */ { A3, BK_LEAP,    8,  34,  43, 3, ALL,  32,  0, 0, 0, 0 },
    /* NIMROD      */ { A1, BK_HIT,     8,  14,  43, 3, ALL,  80,  0, 0, 0, 0 },
    /* NIMGUN      */ { A2, BK_VOLLEY, 11,  21,  50, 3, ALL,  54,  0, 8, FX_FIREBALL, 52 },
    /* QUEEN       */ { A1, BK_HIT,    24,  26,  37, 3, ALL,  68,  0, 0, 0, 0 },
    /* QUEENGUN    */ { A2, BK_SHOT,   33,   0,  50, 3, ALL,  36,  0, 16, FX_BOLT, 50 },
    /* JUG         */ { A1, BK_HIT,     8,  14,  25, 3, ALL,  80,  0, 0, 0, 0 },
    /* JUGROCK     */ { A2, BK_SHOT,   25,   0,  40, 3, ALL,  90,  0, 10, FX_FIREBALL, 58 },
    /* MONO        */ { A1, BK_HIT,    12,  14,  53, 3,   2, 118, 20, 0, 0, 0 },
    /* MONOFAR     */ { A2, BK_HIT,    22,  26,  60, 3, ALL, 134,  0, 0, 0, 0 },
    /* MONOERUPT   */ { A3, BK_ERUPT,  32,  36,  60, 3, ALL,  22,  0, 0, FX_BOLT, 40 },
    /* MAG1        */ { A1, BK_HIT,    14,  18,  45, 3, ALL,  88,  0, 0, 0, 0 },
    /* MAG2        */ { A2, BK_HIT,     8,  10,  60, 4,   1,  88, 20, 0, 0, 0 },
    /* MAGGUN      */ { A3, BK_SHOT,   21,   0,  45, 4, ALL,  32,  0, 11, FX_BOLT, 66 },
    /* MAGAIR      */ { A4, BK_ERUPT,  26,  30,  40, 3, ALL,  26,  0, 0, FX_BOLT, 40 },
};

/* ---- the kinds. reach, depth: from where he strikes; far: from where he may shoot; speed: 1/256 pixel in 1/60 s;
 * two ways to go on striking, one of them picked each time; shot: what he does from far away */
typedef struct { uint8_t reach, depth, far; uint16_t speed; uint8_t guard, metal, blows[2][3], shot; } EnemyDef;
static const EnemyDef DEFS[EN_TYPE_COUNT] = {
    /* SENTINEL   */ {  48,  6, 160, 272,  3, 1, { { B_SENT1, B_SENT2, B_SENT3 }, { B_SENT1, B_SENT1, B_SENT2F } }, B_SENTGUN },
    /* HEAVY      */ {  58,  7,  80, 304,  3, 1, { { B_HEAVY, 0, 0 }, { B_HEAVY, 0, 0 } }, B_HEAVYGUN },
    /* ALLIGATOR  */ { 136,  7, 137, 272,  3, 0, { { B_GATOR, 0, 0 }, { B_GATOR, 0, 0 } }, 0 },
    /* HOVER      */ { 120,  9, 255, 480,  3, 1, { { B_HOVER, 0, 0 }, { B_HOVER, 0, 0 } }, 0 },
    /* PYRO       */ { 110,  8, 111, 400, 48, 0, { { B_PYRO, 0, 0 }, { B_PYRO, 0, 0 } }, B_PYROGUN },
    /* BLOB       */ {  96, 14,  97, 240, 48, 0, { { B_BLOBFAR, 0, 0 }, { B_BLOBFAR, 0, 0 } }, 0 },
    /* WENDIGO    */ {  80, 11, 112, 416, 48, 0, { { B_WEND1, B_WEND2, 0 }, { B_WEND1, B_WEND2, 0 } }, B_WENDLEAP },
    /* NIMROD     */ {  72, 11,  80, 320, 48, 1, { { B_NIMROD, 0, 0 }, { B_NIMROD, 0, 0 } }, B_NIMGUN },
    /* WHITEQUEEN */ {  60,  9,  76, 368, 48, 0, { { B_QUEEN, 0, 0 }, { B_QUEEN, 0, 0 } }, B_QUEENGUN },
    /* JUGGERNAUT */ {  74, 12,  84, 288, 48, 0, { { B_JUG, 0, 0 }, { B_JUG, 0, 0 } }, B_JUGROCK },
    /* MONOLITH   */ { 112,  9, 113, 272, 48, 0, { { B_MONO, 0, 0 }, { B_MONO, 0, 0 } }, B_MONOFAR },
    /* MAGNETO    */ {  80, 10,  81, 344, 48, 0, { { B_MAG1, 0, 0 }, { B_MAG2, 0, 0 } }, B_MAGGUN },
};

static uint16_t seed = 0xACE1;
static uint8_t rnd(void) {
    seed = (uint16_t)((seed >> 1) ^ ((seed & 1) ? 0xB400 : 0));
    return (uint8_t)(seed ^ g_game.frame);
}

static void set_state(Enemy *e, uint8_t st) {
    const AnimDef *ad = &ENEMY_ANIM_TABLE[g_game.cast][e->role][st];
    e->state = st;
    e->anim_idx = 0;
    e->anim_timer = ((const SprFrame *)SPR_FRAMES_ADDR)[ad->start_fid].dur;
    e->cur_fid = ad->start_fid;
    e->hit_done = 0;
    e->ai_timer = 0;
    if (st != EANIM_WALK) e->mx = e->my = 0;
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
    e->aim = s->aim;
    e->inside = 0;
    e->is_boss = (uint8_t)boss;
    e->x = x; e->y = s->y; e->z = 0; e->vz = 0; e->vx = 0;
    e->fx = e->fy = 0;
    e->mx = e->my = 0;
    e->facing_left = (x > g_game.cam_x + 160);
    e->hp = e->max_hp = s->strength;
    e->guard = e->full_guard = DEFS[s->type].guard;
    e->flash_timer = 0;
    /* a place of his own among the twelve round the player: 0-5 to the right, 6-11 to the left */
    e->place = (uint8_t)(g_game.spawned++ % 6 + (s->behind ? 6 : 0));
    e->target = (uint8_t)(slot & 1);
    e->wait = e->hold = e->air = e->chain = e->pose = e->held = e->tossed = 0;
    e->enter = 0;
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

static int16_t absi(int16_t v) { return v < 0 ? (int16_t)-v : v; }

/* His man: the one he already has, or the other if that one is gone */
static Player *his_man(Enemy *e) {
    if (!g_players[e->target].active) e->target ^= 1;
    return g_players[e->target].active ? &g_players[e->target] : 0;
}

/* Someone on the ground, getting up or in the middle of his power is left alone */
static int can_be_hit(const Player *p) {
    return p->active && p->hp > 0 && !p->safe_timer && !p->invuln_timer &&
           p->state != HANIM_KNOCKDOWN && p->state != HANIM_GETUP && p->state != HANIM_POWER && p->state != HANIM_THROW;
}

/* ---- the arcade's question, asked every time he thinks: what is his man good for right now? */
enum { D_NOTHING = 0, D_TOO_CLOSE, D_STRIKE, D_SHOOT, D_BACK };
static int decide(Enemy *e, const EnemyDef *d) {
    Player *p = his_man(e);
    if (!p || !e->inside) return D_NOTHING;
    /* the moment after a blow doesn't put them off, only the ground does */
    if (p->hp > 0 && !p->invuln_timer && p->state != HANIM_KNOCKDOWN && p->state != HANIM_GETUP && p->state != HANIM_POWER && p->state != HANIM_THROW &&
        absi((int16_t)(p->y - e->y)) <= d->depth) {
        int16_t dx = absi((int16_t)(p->x - e->x));
        if (dx <= 18) return D_TOO_CLOSE;
        if (dx <= d->reach) return D_STRIKE;
        if ((p->z > 0 || dx >= d->far) && e->aim && rnd() <= e->aim) return D_SHOOT;
        return D_NOTHING;
    }
    if (g_players[e->target ^ 1].active) e->target ^= 1;      /* the other one, then */
    else if (absi((int16_t)(p->x - e->x)) <= 18 && absi((int16_t)(p->y - e->y)) <= d->depth) return D_BACK;     /* room to get up */
    return D_NOTHING;
}

/* ---- walking. Angles: 0 right, 64 towards the viewer, 128 left, 192 away */
static int16_t sine(uint8_t a) {
    static const uint8_t SINE[17] = { 0, 25, 50, 74, 98, 121, 142, 162, 181, 198, 213, 226, 237, 245, 251, 254, 255 };
    uint8_t q = a & 63;
    int16_t v = SINE[((a & 64) ? 64 - q : q) >> 2];
    return (a & 128) ? (int16_t)-v : v;
}
static uint8_t angle_to(int16_t dx, int16_t dy) {
    static const uint8_t ARC[9] = { 0, 5, 10, 15, 19, 23, 26, 29, 32 };
    int16_t ax = absi(dx), ay = absi(dy);
    uint8_t a;
    if (!ax && !ay) return 0;
    if (ax >= ay) a = ARC[(uint16_t)(ay << 3) / (uint16_t)ax];
    else a = (uint8_t)(64 - ARC[(uint16_t)(ax << 3) / (uint16_t)ay]);
    if (dx < 0) a = (uint8_t)(128 - a);
    return dy < 0 ? (uint8_t)-a : a;
}
static void go(Enemy *e, uint8_t a, uint16_t speed) {
    e->angle = a;
    e->mx = (int16_t)(((int32_t)sine((uint8_t)(a + 64)) * (int16_t)speed) >> 8);
    e->my = (int16_t)(((int32_t)sine(a) * (int16_t)speed) >> 8);
}
static void other_side(Enemy *e) { e->place = (uint8_t)(e->place >= 6 ? e->place - 6 : e->place + 6); }
static void stand(Enemy *e, uint8_t wait) { set_state(e, EANIM_IDLE); e->wait = wait; e->hold = 0; }

/* Can one stand beside the player there, near enough to his lane to strike? */
enum { PLACE_FREE, PLACE_WALL, PLACE_OFF_SCREEN };
static int beside(const Player *p, int16_t dx) {
    int16_t x = (int16_t)(p->x + dx), sx = (int16_t)(x - g_game.cam_x);
    if (sx < 20 || sx > 300) return PLACE_OFF_SCREEN;
    return on_floor(x, p->y) || on_floor(x, (int16_t)(p->y + 6)) || on_floor(x, (int16_t)(p->y - 6)) ? PLACE_FREE : PLACE_WALL;
}

/* Which way to his place beside the player: straight in when he is on that side already, else round him, one step behind or
 * in front; and when that has taken him past, a rest and then the other side. */
static void find_way(Enemy *e, const Player *p, uint16_t speed) {
    int right = e->place < 6;                       /* everything mirrored for those on the left */
    int here = beside(p, right ? 32 : -32), there = beside(p, right ? -32 : 32);
    if (e->inside && here == PLACE_WALL && there == PLACE_FREE) {
        other_side(e);                              /* his place is inside a wall */
        right = !right;
        there = here; here = PLACE_FREE;
    }
    int only = e->inside && here == PLACE_FREE && there == PLACE_WALL;      /* no use in changing sides: he goes round him */
    int16_t dx = right ? (int16_t)(e->x - p->x) : (int16_t)(p->x - e->x);
    int16_t dy = (int16_t)(e->y - p->y), ty = p->y;
    if (!e->inside) {                               /* first of all onto the screen */
        e->facing_left = (uint8_t)(e->x > g_game.cam_x + 160);
        go(e, e->facing_left ? 128 : 0, speed);
        return;
    }
    if (dx > 16) {
        e->facing_left = (uint8_t)right;
        if (absi(dy) <= 5) { go(e, right ? 128 : 0, speed); return; }
    } else {
        e->facing_left = (uint8_t)!right;
        if (absi(dy) > 12 || only) ty = (int16_t)(p->y + (dy < 0 ? -24 : 24));
        else if (dx < -32) { other_side(e); stand(e, 22); return; }
        else { go(e, right ? 128 : 0, speed); return; }
    }
    go(e, angle_to((int16_t)(p->x + (right ? 32 : -32) - e->x), (int16_t)(ty - e->y)), speed);
}

/* Not two in one place: one look at one colleague each time he thinks */
static void keep_apart(Enemy *e, int i, uint16_t speed) {
    if (++e->look >= MAX_ENEMIES) e->look = 0;
    const Enemy *o = &g_enemies[e->look];
    if (e->look == i || !o->active || o->state == EANIM_DOWN) return;
    if (absi((int16_t)(e->x - o->x)) > 28 || absi((int16_t)(e->y - o->y)) > 24) return;
    if (o->state >= EANIM_ATK1 && o->state <= EANIM_ATK4) {
        other_side(e);
        go(e, o->facing_left ? 0 : 128, speed);
        e->hold = 18;
    } else if (rnd() < 56) {
        if (++e->place >= 12) e->place = 0;
        stand(e, 24);
    } else {
        other_side(e);
        go(e, (uint8_t)(o->angle + 96), speed);
        e->hold = 18;
    }
}

/* ---- blows */
static void begin(Enemy *e, uint8_t blow) {
    const Player *p = &g_players[e->target];
    const Blow *b = &BLOWS[blow];
    e->blow = blow;
    e->contacts = 0;
    set_state(e, b->anim);
    e->facing_left = (uint8_t)(p->x < e->x);
    switch (b->kind) {
        case BK_LEAP:               /* so far that he comes down on him */
            e->mx = (int16_t)(((int32_t)(p->x - e->x) << 8) / b->t1);
            e->vz = 17;
            break;
        case BK_CHARGE:
            e->mx = (int16_t)(e->facing_left ? -(b->v << 8) : (b->v << 8));
            e->vz = 20;
            break;
        case BK_BACK:
            e->mx = e->facing_left ? 900 : -900;
            e->mark = e->x;
            e->vz = 15;
            break;
        case BK_HOP:
            e->mx = e->facing_left ? -664 : 664;
            e->vz = 24;
            break;
    }
}

static int reach_hits(const Enemy *e, const Player *p, uint8_t reach, uint8_t depth) {
    int16_t dx = (int16_t)(p->x - e->x);
    if (e->facing_left) dx = (int16_t)-dx;
    return dx >= -12 && dx <= reach && absi((int16_t)(p->y - e->y)) <= depth;
}

/* everybody it touches; returns whether it touched someone */
static uint8_t strike(Enemy *e, const Blow *b, uint8_t depth, uint8_t reach) {
    uint8_t hit = 0, last = (uint8_t)(b->again && e->contacts >= (b->guard == 1 ? 2 : 1));
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!can_be_hit(p) || p->z > 30 + e->z || !reach_hits(e, p, reach, depth)) continue;
        combat_damage_player(i, b->bar, last ? ALL : b->guard, (p->x < e->x) ? -1 : 1);
        hit = 1;
    }
    return hit;
}

/* the same for something that happens at a place */
static uint8_t blast(Enemy *e, const Blow *b, int16_t y) {
    uint8_t hit = 0;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &g_players[i];
        if (!can_be_hit(p) || p->z > 40 || absi((int16_t)(p->x - e->mark)) > b->reach || absi((int16_t)(p->y - y)) > 12) continue;
        combat_damage_player(i, b->bar, b->guard, (p->x < e->mark) ? -1 : 1);
        hit = 1;
    }
    return hit;
}

static void shoot(Enemy *e, const Blow *b, int16_t v) {
    int dir = e->facing_left ? -1 : 1;
    FxObj *f = spawn_fx(FXK_SHOT, b->fx, 2, (int16_t)(e->x + dir * b->reach), e->y, b->muzzle, (int16_t)(dir * v), 0, b->bar, 90, e->facing_left);
    if (f) f->guard = b->guard;
    sfx_play(e->type == EN_PYRO ? SFX_FIRE : e->type == EN_JUGGERNAUT ? SFX_ROCK : b->fx == FX_BOLT ? SFX_BOLT : SFX_LASER, 4);
}

/* One picture of an attack. Returns 1 when it is over */
static int attack(Enemy *e, const EnemyDef *d) {
    const Blow *b = &BLOWS[e->blow];
    uint8_t t = ++e->ai_timer, depth = (uint8_t)(d->depth + 4);
    if (t == 1 && b->kind <= BK_SHOT) sfx_play(e->type == EN_HOVER_SENT ? SFX_HOVER : SFX_SWING, 2);
    switch (b->kind) {
        case BK_HIT:
            if (e->contacts < (!b->again ? 1 : b->guard == 1 ? 3 : 2)) {
                uint8_t s = b->t0, len = (uint8_t)(b->t1 - b->t0);
                if (e->contacts) s = (uint8_t)(s + b->again);
                if (e->contacts > 1) s = (uint8_t)(s + b->again);
                if (t >= s && !e->hit_done) e->hit_done = strike(e, b, depth, (len >= 4 && t < s + len) ? b->reach >> 1 : b->reach);   /* the arm stretches */
                if (t >= s + len) { e->contacts++; e->hit_done = 0; }
            }
            break;
        case BK_SHOT:   if (t == b->t0) shoot(e, b, b->v); break;
        case BK_VOLLEY: if (t >= b->t0 && t <= b->t1 && ((t - b->t0) & 3) == 0) shoot(e, b, b->v); break;
        case BK_LEAP:
        case BK_CHARGE:
            if (t == b->t1) e->mx = 0;
            if (!e->hit_done && t >= b->t0 && t <= b->t1 + 4) e->hit_done = strike(e, b, depth, b->reach);
            break;
        case BK_BREATH:
            if (t < b->t0 || t > b->t1) break;
            if (((t - b->t0) & 7) == 0) {
                int16_t out = (int16_t)(44 + ((t - b->t0) & 24) * 2);
                spawn_fx(FXK_SPARK, FX_EXPLODE, 2, (int16_t)(e->x + (e->facing_left ? -out : out)), e->y + 1, b->muzzle, 0, 0, 0, 11, 0);
                if (t == b->t0) sfx_play(SFX_FIRE, 4);
            }
            if (!e->hit_done && t >= b->t0 + 6) e->hit_done = strike(e, b, depth, b->reach);
            break;
        case BK_ERUPT:
            if (t == b->t0 - 14) { e->mark = g_players[e->target].x; e->mark_y = g_players[e->target].y; }
            if (t == b->t0) {
                spawn_fx(FXK_EXPLODE, FX_EXPLODE, 2, e->mark, (int16_t)(e->mark_y + 1), b->muzzle, 0, 0, 0, 40, 0);
                sfx_play(SFX_BOLT, 4);
            }
            if (!e->hit_done && t >= b->t0 && t <= b->t1) e->hit_done = blast(e, b, e->mark_y);
            break;
        case BK_BACK:
            if (t == 31) e->mx = 0;
            if (t == b->t0) {
                spawn_fx(FXK_EXPLODE, FX_EXPLODE, 2, e->mark, (int16_t)(e->y + 1), 14, 0, 0, 0, 40, 0);
                sfx_play(SFX_EXPLODE, 4);
                blast(e, b, e->y);
            }
            break;
    }
    return t >= b->len;
}

/* What he does with the answer. Returns 1 when that begins something */
static int act(Enemy *e, const EnemyDef *d, int what) {
    const Player *p = &g_players[e->target];
    int16_t dx = absi((int16_t)(p->x - e->x));
    if (!what) return 0;
    int brute = e->type == EN_JUGGERNAUT || e->type == EN_MAGNETO || e->type == EN_BLOB || e->type == EN_PYRO || e->type == EN_ALLIGATOR;
    if (what == D_STRIKE || (what == D_TOO_CLOSE && brute)) {       /* those five strike from any distance */
        uint8_t b;
        e->chain = (uint8_t)(rnd() & 1);
        e->chain_n = 0;
        b = d->blows[e->chain][0];
        if (e->type == EN_PYRO && dx < 60 && rnd() < 110) b = B_PYROHOP;
        if (e->type == EN_BLOB && dx <= 60) b = B_BLOB;
        if (e->type == EN_ALLIGATOR && e->aim && rnd() <= e->aim) b = B_GATORGUN;
        begin(e, b);
        return 1;
    }
    if (what == D_SHOOT) {
        if (!d->shot) return 0;
        begin(e, (e->type == EN_MONOLITH && dx > 134) ? B_MONOERUPT : d->shot);
        return 1;
    }
    if (what == D_TOO_CLOSE && e->type == EN_HEAVY_SENT) { begin(e, B_HEAVYBACK); return 1; }
    if (e->hold > 3) return 0;                                      /* is on his way already */
    if (e->state != EANIM_WALK) set_state(e, EANIM_WALK);
    e->facing_left = (uint8_t)(p->x < e->x);
    go(e, e->facing_left ? 0 : 128, d->speed);                      /* one second backwards */
    e->hold = 30;
    return 1;
}

/* The flying Sentinels only pass: along the player's lane from edge to edge, striking on the way */
static void hover_think(Enemy *e, const EnemyDef *d, const Player *p) {
    int16_t sx = (int16_t)(e->x - g_game.cam_x);
    if (e->state != EANIM_WALK) set_state(e, EANIM_WALK);
    if (e->hold) {                                          /* at the edge: into his lane */
        int16_t dy = (int16_t)(p->y - e->y);
        e->hold--;
        e->facing_left = (uint8_t)(sx > 160);
        e->mx = 0;
        e->my = (absi(dy) <= 3) ? 0 : (dy > 0 ? 520 : -520);
        return;
    }
    e->my = 0;
    if (e->facing_left ? sx < 34 : sx > 286) { e->hold = 14; e->mx = 0; return; }
    e->mx = e->facing_left ? -860 : 860;
    if (!reach_hits(e, p, d->reach, 60)) e->chain = 0;      /* one blow each time he passes */
    else if (e->inside && !e->chain && can_be_hit(p) && reach_hits(e, p, d->reach, d->depth)) {
        int16_t mx = e->mx;
        e->chain = 1;
        begin(e, B_HOVER);
        e->mx = mx;
    }
}

/* Magneto rises after some of his attacks, stays up for a while and strikes from there */
static void magneto_air(Enemy *e, const Player *p) {
    if (e->air > 200) { if (e->z < 34) e->z++; }
    else if (e->air < 36 && e->z > 0) e->z--;
    if (g_game.frame & 1) return;
    if (--e->air == 0) { e->z = 0; stand(e, 1); return; }
    if (e->state != EANIM_IDLE || !p) return;
    e->facing_left = (uint8_t)(p->x < e->x);
    if (e->air > 60 && (e->air & 63) == 0 && can_be_hit(p)) begin(e, B_MAGAIR);
    else if ((e->air & 7) == 0) go(e, angle_to((int16_t)(p->x - e->x), (int16_t)(p->y - e->y)), 90);
}

/* He wants to change lanes and a wall is in the way: along it to where that lane is free */
static void round_wall(Enemy *e) {
    int16_t y = (int16_t)(e->y + (e->my < 0 ? -8 : 8)), in = e->x - g_game.cam_x < 160 ? 1 : -1;
    if (y < LANE_Y_MIN || y > LANE_Y_MAX || on_floor(e->x, y)) return;
    for (int16_t d = 8; d <= 96; d += 8) {
        if (on_floor((int16_t)(e->x + in * d), y)) { e->x += in; return; }
        if (on_floor((int16_t)(e->x - in * d), y)) { e->x -= in; return; }
    }
}

static void think(Enemy *e, int i, const EnemyDef *d) {
    Player *p = his_man(e);
    if (!p) { if (e->state != EANIM_IDLE) stand(e, 1); return; }
    if (e->type == EN_HOVER_SENT) { hover_think(e, d, p); return; }
    if (e->state == EANIM_IDLE && e->wait >= POSE) { if (--e->wait == POSE) e->wait = 0; return; }
    if (e->pose && --e->pose == 0) {
        uint8_t n = e->type == EN_NIMROD ? 44 : e->type == EN_MAGNETO ? 107 : e->type == EN_WHITEQUEEN ? 21 : 0;
        if (n) { stand(e, (uint8_t)(POSE + n)); return; }
    }
    int what = decide(e, d);
    if (what && act(e, d, what)) return;
    if (e->state == EANIM_IDLE) {
        if (e->wait) { e->wait--; return; }
        set_state(e, EANIM_WALK);
    }
    if (e->inside && e->hold <= 3) {
        keep_apart(e, i, d->speed);
        if (e->state != EANIM_WALK) return;
    }
    if (e->hold <= 1 || (e->hold < 4 && (e->mx | e->my) == 0)) {
        find_way(e, his_man(e), d->speed);
        if (e->state != EANIM_WALK) return;
        e->hold = 3;
    } else e->hold--;
    /* the edges of the screen turn him round, and he tries the other side */
    int16_t sx = (int16_t)(e->x - g_game.cam_x);
    if (e->inside && e->mx < 0 && sx < 28) { go(e, 0, d->speed); other_side(e); e->hold = 20; }
    else if (e->inside && e->mx > 0 && sx > 292) { go(e, 128, d->speed); other_side(e); e->hold = 20; }
}

/* ---- how the bosses come, as in the arcade. x: where on the screen he stands afterwards; dx: how far from there he begins; z: how
 * high; until: the picture in which he is down; wait: how long he poses then. Row 8 is the last Magneto, who comes out of the air.
 * On Asteroid M those from the earlier stages simply walk in */
#define ENTRANCES 9
static const struct { int16_t x, dx, z; uint8_t until; uint16_t wait; uint8_t open; } COMES[ENTRANCES] = {
    /* PYRO       */ { 170, 144,  88,  22, 182, 0 },    /* flies in on his flames */
    /* BLOB       */ { 240,   0,   0,   0, 315, 210 },  /* stands there, sure of himself */
    /* WENDIGO    */ { 230, 126,   0,  28,  30, 0 },    /* leaps in from the edge */
    /* NIMROD     */ { 160,   0, 256,  96, 100, 12 },   /* drops from the sky and brakes */
    /* WHITEQUEEN */ { 178,  78, 224,  53, 279, 0 },    /* jumps down from above */
    /* JUGGERNAUT */ { 296,   0,   0,   0, 104, 0 },
    /* MONOLITH   */ { 230, 126,   0,  28,  30, 0 },
    /* MAGNETO    */ { 296,   0,   0,   0, 300, 0 },
    /* the last   */ { 170,  83, 112,  28, 405, 0 },
};
static uint8_t coming;              /* row of the one on his way */

static int stands_there(int row) { return COMES[row].until == 0; }

/* the height so many pictures after he appeared */
static int16_t drop(int row, uint8_t t) {
    static const uint8_t NIMROD_Z[9] = { 255, 248, 213, 150, 67, 23, 14, 5, 0 };
    static const uint8_t QUEEN_Z[6] = { 224, 216, 181, 118, 28, 0 };
    const uint8_t *z = row == EN_NIMROD - EN_PYRO ? NIMROD_Z : QUEEN_Z;
    int16_t u = COMES[row].until;
    if (t >= u) return 0;
    if (row == EN_WENDIGO - EN_PYRO || row == EN_MONOLITH - EN_PYRO) return (int16_t)((t * (u - t)) >> 2);
    if (z == NIMROD_Z || row == EN_WHITEQUEEN - EN_PYRO) {
        uint8_t k = 0;
        while (t >= 12) { t -= 12; k++; }
        return (int16_t)(z[k] - ((z[k] - z[k + 1]) * t * 21 >> 8));
    }
    if (row == 0) return (int16_t)(COMES[0].z - ((t * t * 46) >> 8));
    return (int16_t)(COMES[row].z - t * 4);
}

static void entrance(Enemy *e, const AnimDef *ad) {
    int row = coming, down = ENTER_SEEN + COMES[row].until;
    e->enter++;
    if (e->enter < ENTER_SEEN) return;
    if (e->enter < (uint16_t)down) {
        uint8_t t = (uint8_t)(e->enter - ENTER_SEEN);
        int16_t left = (int16_t)(((int32_t)COMES[row].dx * (COMES[row].until - t)) / COMES[row].until);
        e->x = (int16_t)(g_game.cam_lock_x + COMES[row].x + left);
        e->z = drop(row, t);
        if (row == EN_NIMROD - EN_PYRO && t == 41) set_state(e, EANIM_POSE);
    } else if (e->enter == (uint16_t)down) {
        e->x = (int16_t)(g_game.cam_lock_x + COMES[row].x);
        e->z = 0;
        if (e->state != EANIM_POSE) set_state(e, EANIM_POSE);
        if (COMES[row].z || row == EN_WENDIGO - EN_PYRO || row == EN_MONOLITH - EN_PYRO) {
            sfx_play(SFX_FALL, 3);
            if (row != EN_NIMROD - EN_PYRO) g_game.screen_shake = 6;
        }
    }
    if ((int)e->enter >= down + COMES[row].open) e->inside = 1;              /* from now on he can be hit */
    if ((int)e->enter >= down + COMES[row].wait) { e->enter = 0; e->inside = 1; stand(e, 1); return; }
    anim_step(ad, &e->anim_idx, &e->anim_timer, 1);
    e->cur_fid = ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state].start_fid + e->anim_idx;
}

static void enemy_update(int i) {
    Enemy *e = &g_enemies[i];
    if (e->held) {                          /* the hero moves him; if something came between them, he falls */
        if (--e->held == 0) { set_state(e, EANIM_DOWN); e->vx = e->vz = 0; }
        else return;
    }
    if (e->flash_timer && e->enter) e->flash_timer--;
    if (e->enter) { entrance(e, &ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state]); return; }
    const EnemyDef *d = &DEFS[e->type];
    const AnimDef *ad = &ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state];
    int attacking = e->state >= EANIM_ATK1 && e->state <= EANIM_ATK4;

    if (e->flash_timer) e->flash_timer--;
    int thrown = e->state == EANIM_DOWN && (e->z > 0 || e->vz > 0);
    if (thrown) e->x += e->vx >> 1;
    else if (e->vx) {
        e->x += e->vx;
        if ((g_game.frame & 1) || e->z == 0) e->vx += (e->vx > 0) ? -1 : 1;
    }
    if (e->air) magneto_air(e, his_man(e));
    else if (e->z > 0 || e->vz) {
        e->z += e->vz >> 2;
        e->vz -= (attacking || thrown) ? 1 : 2;
        if (e->z <= 0) { e->z = 0; e->vz = 0; if (thrown) { e->vx = 0; sfx_play(SFX_FALL, 3); } }
    }
    int ended = anim_step(ad, &e->anim_idx, &e->anim_timer, e->state == EANIM_IDLE || e->state == EANIM_WALK);

    switch (e->state) {
        case EANIM_DOWN:
            if (e->hp <= 0 && e->is_boss && (g_game.frame & 7) == 0 && e->ai_timer < 70) {
                spawn_fx(FXK_SPARK, FX_EXPLODE, 2, e->x + (int16_t)((g_game.frame * 13) & 63) - 32, e->y + 1,
                         (int16_t)((g_game.frame * 7) & 63), 0, 0, 0, 11, 0);
                sfx_play(SFX_EXPLODE, 6);
            }
            if (e->tossed && e->z > 0) { if (e->tossed < 250) e->tossed++; break; }
            if (!ended && e->ai_timer == 0 && !e->tossed) break;
            if (e->z > 0) break;
            e->ai_timer++;
            if (e->hp > 0) {                    /* a boss is up after a second, a soldier takes almost three */
                if (e->ai_timer > (e->is_boss ? 28 : 114)) set_state(e, EANIM_GETUP);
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
            if (ended) stand(e, 1);
            break;
        case EANIM_HURT:
            if (++e->ai_timer >= 15) stand(e, 1);
            break;
        case EANIM_ATK1: case EANIM_ATK2: case EANIM_ATK3: case EANIM_ATK4:
            if (attack(e, d)) {
                uint8_t was = e->blow, next = 0;
                if (was == B_PYROHOP) { if (rnd() < 110) next = B_PYROKICK; }
                else if (BLOWS[was].kind == BK_HIT && e->type != EN_HOVER_SENT && ++e->chain_n < 3 && decide(e, d)) next = d->blows[e->chain][e->chain_n];
                if (next) begin(e, next);
                else if (e->type == EN_HOVER_SENT) set_state(e, EANIM_WALK);
                else {
                    stand(e, 1);
                    if (e->type == EN_MAGNETO && !e->air && rnd() < 70) e->air = 250;
                    else if (e->type >= EN_PYRO && rnd() < 90) e->pose = 12;    /* on his guard a moment later */
                }
            }
            break;
        default:
            if (!e->air && ((g_game.frame ^ (uint32_t)i) & 1)) think(e, i, d);
    }
    if (e->mx) { int32_t v = ((int32_t)e->x << 8) + e->fx + e->mx; e->x = (int16_t)(v >> 8); e->fx = (uint8_t)v; }
    if (e->my) { int32_t v = ((int32_t)e->y << 8) + e->fy + e->my; e->y = (int16_t)(v >> 8); e->fy = (uint8_t)v; }
    if (e->inside && e->my && absi(e->mx) < 128 && e->type != EN_HOVER_SENT) round_wall(e);
    lane_clamp(e->x, &e->y);
    int16_t sx = e->x - g_game.cam_x;
    if (sx >= 28 && sx <= 292) e->inside = 1;
    if (e->inside) {
        if (sx < 18)  e->x = g_game.cam_x + 18;
        if (sx > 302) e->x = g_game.cam_x + 302;
        if (e->type != EN_HOVER_SENT && !on_floor(e->x, LANE_Y_MAX) && !on_floor(e->x, LANE_Y_MIN) && !on_floor(e->x, 176) && !on_floor(e->x, e->y))
            e->x += sx < 160 ? 1 : -1;          /* a wall from front to back */
    }
    e->cur_fid = ENEMY_ANIM_TABLE[g_game.cast][e->role][e->state].start_fid + e->anim_idx;
    if (e->tossed) e->cur_fid = ENEMY_ANIM_TABLE[g_game.cast][e->role][EANIM_HELD].start_fid + (e->tossed < 7 ? 1 : e->tossed < 15 ? 2 : 3);
}

/* A boss fights alone and has the enemies' colours to himself. Returns 1 when he may come. */
static int boss_enter(const Spawn *s) {
    uint8_t cast = (uint8_t)(BOSS_CAST + s->type);
    for (int i = 0; i < MAX_FX; i++) if (g_fx[i].kind == FXK_SHOT || g_fx[i].kind == FXK_POWER || g_fx[i].kind == FXK_EXPLODE) g_fx[i].active = 0;
    if (g_game.cast != cast) render_cast(cast);
    spawn_enemy(4, s);
    if (g_game.stage != 6 || s->type == EN_MAGNETO) {
        Enemy *e = &g_enemies[4];
        coming = g_game.stage == 7 ? 8 : (uint8_t)(s->type - EN_PYRO);
        e->facing_left = 1;
        e->x = (int16_t)(g_game.cam_lock_x + COMES[coming].x);
        e->enter = stands_there(coming) ? ENTER_SEEN : 1;       /* those stand there when the camera arrives */
        set_state(e, (stands_there(coming) || coming == 8) ? EANIM_POSE : EANIM_ENTER);
    }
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
    if (g_game.cam_x < g_game.cam_lock_x) {
        /* a boss who stands waiting has to be there before he comes into view */
        const Spawn *s = &SPAWNS[g_game.next];
        if (s->type < EN_PYRO || (g_game.stage == 6 && s->type != EN_MAGNETO) || g_game.stage == 7 || !stands_there(s->type - EN_PYRO) ||
            g_game.cam_x + 320 + 48 < g_game.cam_lock_x + COMES[s->type - EN_PYRO].x) return;
    }
    g_game.wave_out = 1;
    g_game.go_arrow_timer = 0;
}
