/* Music and effects: 5 FM voices, 4 mixed sample streams */
#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

/* Sound effects, the arcade's own */
enum {
    /* in the order of EFFECTS and VOICES in tools/convert_audio.py */
    SFX_HIT,                        /* blows that land */
    SFX_HIT_B,
    SFX_HIT_C,
    SFX_HIT_D,
    SFX_SWING,
    SFX_SWING_WIDE,
    SFX_FALL,                       /* a body meets the floor */
    SFX_EXPLODE,
    SFX_POWER = SFX_EXPLODE + 1,    /* mutant powers, in the order of HERO_* */
    SFX_LASER = SFX_POWER + 6,      /* shots */
    SFX_HOVER,
    SFX_FIRE,
    SFX_ROCK,
    SFX_BOLT,
    SFX_ORB,                        /* things picked up */
    SFX_HEAL,
    SFX_SELECT,
    SFX_HURT_M,                     /* men and women */
    SFX_HURT_F,
    SFX_DIE_M,
    SFX_DIE_F,
    SFX_SHOUT_M,
    SFX_SHOUT_F,
    SFX_BOSS_HURT,
    SFX_VOX_WELCOME,
    SFX_VOX_LAUGH,
    SFX_VOX_XMEN,
    SFX_VOX_KO,
    SFX_VOX_NICE,
    SFX_VOX_CALL,
    SFX_VOX_NAME,                   /* + HERO_*: six names */
    SFX_COUNT = SFX_VOX_NAME + 6
};

/* Songs of the arcade, in the order of SONGS in tools/convert_audio.py */
enum {
    BGM_TITLE = 0, BGM_INTRO, BGM_SELECT,
    BGM_STAGE1, BGM_STAGE2, BGM_STAGE3, BGM_STAGE4, BGM_STAGE5, BGM_STAGE6, BGM_STAGE7, BGM_STAGE8,
    BGM_BOSS, BGM_CLEAR, BGM_ENDING,
    BGM_TITLE2, BGM_CALL, BGM_ISLAND, BGM_KITTY, BGM_CALL2, BGM_SPACE,      /* under the story scenes */
    BGM_NONE = 255
};

void audio_init(void);
void sfx_play(uint8_t sfx_id, uint8_t prio);
void bgm_play(uint8_t track_id);
void bgm_stop(void);
uint8_t bgm_playing(void);       /* BGM_NONE when a song that plays once is over */
void audio_note(uint8_t stream, uint16_t id);   /* a sound of a story scene on stream 3, or on 2 while something is said */
void audio_update(void);

/* Cartridges over 4 MB show the 512 KB pages of the program's choice at 0x300000 and 0x380000 */
#define BANK_300000 (*(volatile uint8_t *)0xA130FD)
#define BANK_380000 (*(volatile uint8_t *)0xA130FF)

#endif
