/* Data structures and constants */
#ifndef ENGINE_H
#define ENGINE_H

#include <stdint.h>

/* Game modes */
enum {
    MODE_TITLE = 0,
    MODE_SELECT,
    MODE_SCENE,
    MODE_PLAY,
    MODE_STAGE_CLEAR,
    MODE_GAME_OVER
};

/* Playable Heroes (all 6 X-Men!) */
enum {
    HERO_CYCLOPS = 0,
    HERO_COLOSSUS,
    HERO_WOLVERINE,
    HERO_STORM,
    HERO_NIGHTCRAWLER,
    HERO_DAZZLER,
    HERO_COUNT
};

/* Hero animations (match HERO_ANIMS in tools/convert_sprites.py) */
enum {
    HANIM_IDLE = 0, HANIM_WALK, HANIM_JUMP, HANIM_FLY,
    HANIM_BLOW0, HANIM_BLOW1, HANIM_BLOW2, HANIM_BLOW3, HANIM_BLOW6, HANIM_BLOW7,   /* the arcade's numbers */
    HANIM_BACK, HANIM_STOMP, HANIM_THROW,
    HANIM_HURT, HANIM_KNOCKDOWN, HANIM_GETUP, HANIM_POWER, HANIM_VICTORY, HANIM_WALKUP,
    HANIM_BACKDOWN, HANIM_BACKUP, HANIM_LOOK, HANIM_DROP, HANIM_COUNT       /* pictures of KNOCKDOWN and GETUP for someone hit from behind */
};

/* Enemy & Boss Type Indices (match ENEMY_DEFS in convert_sprites.py) */
enum {
    EN_SENTINEL = 0,
    EN_HEAVY_SENT,
    EN_ALLIGATOR,
    EN_HOVER_SENT,
    EN_PYRO,        /* Stage 1 Boss */
    EN_BLOB,        /* Stage 2 Boss */
    EN_WENDIGO,     /* Stage 3 Boss */
    EN_NIMROD,      /* Stage 4 Boss */
    EN_WHITEQUEEN,  /* Stage 5 Boss */
    EN_JUGGERNAUT,  /* Stage 6 Boss */
    EN_MONOLITH,    /* Stage 7 Boss */
    EN_MAGNETO,     /* Stage 8 Final Boss */
    EN_TYPE_COUNT
};

/* Enemy animations (match ENEMY_STATES) */
enum { EANIM_IDLE = 0, EANIM_WALK, EANIM_ATK1, EANIM_ATK2, EANIM_ATK3, EANIM_ATK4, EANIM_HURT, EANIM_DOWN, EANIM_GETUP,
       EANIM_ENTER, EANIM_POSE, EANIM_HELD, EANIM_COUNT };

/* Effect pictures per stage: the six powers, then COMMON_FX in tools/convert_sprites.py */
enum {
    FX_OPTIC = 0, FX_COLOSSUS, FX_WOLV, FX_STORM, FX_NIGHT, FX_DAZZLER,
    FX_FIREBALL, FX_LASER, FX_BOLT, FX_EXPLODE, FX_COUNT
};

/* Who comes in a stage, from the arcade's own lists (tools/convert_waves.py) */
typedef struct {
    int16_t  cam;           /* where the camera stops for him; equal numbers = one fight */
    uint8_t  type;          /* EN_* */
    uint8_t  behind;        /* comes from the left */
    uint8_t  who;           /* 1 = when one plays, 2 = when two play */
    uint8_t  item;          /* 1 = drops health, 2 = drops mutant power */
    uint8_t  strength;      /* as in the arcade: a soldier 3 for each time he goes down, a boss his whole bar */
    uint8_t  y;
    uint8_t  aim;           /* how readily he shoots, of 256 */
} Spawn;

/* What an effect object is */
enum { FXK_POWER = 0, FXK_SHOT, FXK_SPARK, FXK_ORB, FXK_HEALTH, FXK_EXPLODE };

/* A boss is on his way but not to be seen yet while Enemy.enter is below this */
#define ENTER_SEEN 30

/* Playfield vertical lane bounds (ground Y coordinate in 224px screen space: HUD is 0..31!) */
#define LANE_Y_MIN  136
#define LANE_Y_MAX  216

#define MAX_PLAYERS  2
#define MAX_ENEMIES  5
#define MAX_FX       6

/* Video memory slots for moving pictures (sizes in md/render.c, limits in tools/convert_sprites.py) */
enum { SLOT_P1 = 0, SLOT_P2, SLOT_EN0, SLOT_FX0 = SLOT_EN0 + MAX_ENEMIES, SLOT_FX1, NUM_VRAM_SLOTS };

/* Tables in spr_frames.bin, spr_pieces.bin. One entry of SprFrame per animation step. */
typedef struct {
    uint32_t tile_off;
    uint16_t piece_off;
    uint8_t  n_tiles;
    uint8_t  n_pieces;
    uint8_t  dur;           /* 1/60 s */
    uint8_t  how;           /* SPR_*: where its tiles are */
} SprFrame;
enum { SPR_RAW = 0, SPR_PACKED, SPR_IN_RAM };

typedef struct {
    int16_t  dx;
    int16_t  dy;
    uint8_t  size_bits;     /* hardware size; 0x10 / 0x20 = drawn mirrored / upside down */
    uint8_t  tile_off;
} SprPiece;

typedef struct {
    uint16_t start_fid;
    uint8_t  n_frames;
    uint8_t  hit;           /* the frame that strikes */
} AnimDef;

typedef struct {
    uint8_t  active;
    uint8_t  hero_id;
    uint8_t  facing_left;
    uint8_t  state;         /* HANIM_* */
    int16_t  x;             /* World X (pixels) */
    int16_t  y;             /* Ground Y (LANE_Y_MIN..LANE_Y_MAX) */
    int16_t  z;             /* Height above ground (>= 0) */
    int16_t  vz;            /* when he is thrown: quarters of a pixel */
    int16_t  vx;            /* Knockback / dash velocity */
    int16_t  hp;
    int16_t  max_hp;
    uint8_t  guard;         /* what he still takes before he goes down */
    uint8_t  lives;
    uint8_t  powers;        /* Mutant Power orbs (starts with 3!) */
    uint8_t  combo_step;    /* 0, 1, 2: the third blow brings him down */
    uint8_t  series[3];     /* the three blows of this combo */
    uint8_t  connected;     /* this one landed: only then another follows */
    uint8_t  pressed;       /* pictures since the button was last pushed */
    int8_t   go;            /* which way he jumps */
    uint8_t  base_z;        /* where a flying kick began */
    uint8_t  fx, fy;        /* quarters of a pixel of x and y */
    uint8_t  victim;        /* whom he holds or stands on */
    uint8_t  behind;        /* was hit from behind */
    uint8_t  anim_idx;
    uint8_t  anim_timer;
    uint8_t  state_timer;
    uint8_t  invuln_timer;  /* blinks */
    uint8_t  safe_timer;    /* the moment after a blow */
    uint8_t  hit_done;
    uint32_t score;
    uint16_t cur_fid;
} Player;

typedef struct {
    uint8_t  active;
    uint8_t  type;          /* EN_* */
    uint8_t  is_boss;
    uint8_t  role;          /* 0, 1 = which of the two characters of the cast: picks the pictures */
    uint8_t  item;          /* what he drops (see Spawn) */
    uint8_t  inside;        /* has come onto the screen: stays there, and can be hit */
    uint8_t  aim;           /* how readily he shoots, of 256 */
    uint8_t  guard;         /* what he still takes before he goes down; only then the bar gets shorter */
    uint8_t  full_guard;
    uint8_t  facing_left;
    uint8_t  state;         /* EANIM_* */
    int16_t  x;
    int16_t  y;
    int16_t  z;
    int16_t  vz;
    int16_t  vx;
    int16_t  hp;
    int16_t  max_hp;
    uint8_t  anim_idx;
    uint8_t  anim_timer;
    uint8_t  ai_timer;
    uint8_t  hit_done;
    uint8_t  flash_timer;
    uint8_t  target;        /* which player he is after */
    uint8_t  place;         /* his place round that player: 0-5 to the right, 6-11 to the left */
    uint8_t  wait;          /* stands still so long (1/30 s) */
    uint8_t  pose;          /* takes his guard when this is over */
    uint8_t  hold;          /* keeps his direction so long */
    uint8_t  look;          /* the colleague he looks at next */
    uint8_t  angle;         /* where he walks */
    uint8_t  blow;          /* BLOWS in enemies.c */
    uint8_t  contacts;
    uint8_t  chain, chain_n;
    uint8_t  air;           /* Magneto floats */
    uint8_t  held;          /* a hero has him in his hands */
    uint8_t  tossed;        /* flies through the air since then: so long */
    uint16_t enter;         /* a boss is making his entrance: how long already */
    uint8_t  fx, fy;        /* fractions of x and y */
    int16_t  mx, my;        /* steps, 1/256 pixel */
    int16_t  mark, mark_y;  /* where something is about to happen */
    uint16_t cur_fid;
} Enemy;

typedef struct {
    uint8_t  active;
    uint8_t  kind;          /* FXK_* */
    uint8_t  fx_id;         /* FX_* */
    uint8_t  facing_left;
    uint8_t  owner;         /* 0=P1, 1=P2, 2=Enemy */
    uint8_t  timer;
    uint8_t  anim_idx;
    uint8_t  dmg, guard;    /* what it takes from the bar, and before that */
    int16_t  x;
    int16_t  y;
    int16_t  vx;
    int16_t  vy;
    int16_t  z;             /* height above the ground at y */
    uint8_t  anim_timer;
    uint16_t cur_fid;
} FxObj;

typedef struct {
    uint8_t  mode;
    uint8_t  stage;         /* 0..7 (Stages 1..8) */
    uint8_t  cast;          /* who shares the enemies' colours now: the stage's soldiers or a boss */
    uint8_t  wave;          /* fights that are over */
    uint8_t  wave_out;      /* a fight is on */
    uint8_t  spawned;       /* gives everyone another place round the player */
    uint8_t  spawn_wait;    /* until the next one appears */
    uint16_t next;          /* who comes next, in SPAWNS */
    uint16_t last;
    uint8_t  boss_defeated;
    uint8_t  go_arrow_timer;
    uint8_t  screen_shake;
    uint8_t  flash_frames;
    uint8_t  pause;
    uint8_t  entrance;      /* the heroes are jumping into the stage */
    uint16_t mode_timer;
    uint16_t stage_w_px;    /* Total scrollable stage width in pixels */
    uint16_t stage_wA_tiles;
    uint16_t stage_wB_tiles;
    int16_t  cam_x;         /* Camera left X in world pixels */
    int16_t  start_x;       /* where the first player begins the stage */
    int16_t  cam_lock_x;    /* Max camera X allowed until current wave is cleared! */
    uint8_t  continue_sec;
    uint8_t  sel_p1;        /* Character Select cursor P1 (0..5) */
    uint8_t  sel_p2;        /* Character Select cursor P2 (0..5) */
    uint8_t  sel_p1_locked;
    uint8_t  sel_p2_joined;
    uint8_t  sel_p2_locked;
    uint16_t pad1, pad1_prev, pad1_trig;
    uint16_t pad2, pad2_prev, pad2_trig;
    uint32_t frame;
    uint32_t hi_score;
} GameState;

extern GameState g_game;
extern Player    g_players[MAX_PLAYERS];
extern Enemy     g_enemies[MAX_ENEMIES];
extern FxObj     g_fx[MAX_FX];

void render_load_stage(uint8_t stage_idx);
void render_cast(uint8_t cast);     /* other enemies: their colours and effects */
void render_prepare(void);          /* build the next picture in RAM (any time) */
void render_commit(void);           /* send it (first thing in the vertical blank) */
void render_title_screen(void);
void render_title_update(void);
void render_select_screen(void);
void render_select_refresh(void);
uint8_t render_scene(uint8_t id, uint16_t skip);     /* plays a story scene (SCENE_* in layout.h) */
void frame_inputs(void);
void render_fade(int8_t dir);       /* 1 = to picture, -1 = to black; runs in render_commit */
void render_fade_wait(void);
void render_slot_clear(int slot);   /* forget the picture of whoever used the slot before */
void hud_text(int x, int y, const char *s);
void render_text(int x, int y, const char *s);
void render_num(int x, int y, uint32_t v, int digits);

void combat_init_player(int p_idx, uint8_t hero_id, int16_t start_x, int16_t start_y);
void combat_least_powers(int i);     /* at least one mutant power for each player in the game */
void combat_update_players(void);
void combat_animate_players(uint8_t pose);
void combat_entrance(void);
void combat_walk_out(void);
void combat_update_fx(void);
void combat_damage_enemy(int e_idx, int p_idx, uint8_t bar, uint8_t guard, int dir);
void combat_damage_player(int p_idx, uint8_t bar, uint8_t guard, int dir);
FxObj *spawn_fx(uint8_t kind, uint8_t fx_id, uint8_t owner, int16_t x, int16_t y, int16_t z,
                int16_t vx, int16_t vy, uint8_t dmg, uint8_t timer, uint8_t left);
void lane_clamp(int16_t x, int16_t *y);
int  on_floor(int16_t x, int16_t y);
int16_t floor_from(int16_t x, int16_t y);
int  anim_step(const AnimDef *ad, uint8_t *idx, uint8_t *timer, int loop);

void enemies_init_stage(uint8_t stage_idx);
void enemies_update(void);

/* One of the arcade's story scenes: which speech and which page of the cartridge, where in it */
typedef struct { uint8_t mode, pcm, page, pad; uint32_t offset; } SceneDef;

#endif
