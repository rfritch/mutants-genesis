/* Music and effects: 5 FM voices, 4 mixed sample streams */
#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

/* Sound Effect IDs (100% real Konami K054539 arcade samples!) */
enum {
    SFX_PUNCH = 0,
    SFX_HEAVY_HIT,
    SFX_SWING,
    SFX_EXPLODE,
    SFX_MUTANT_PWR,
    SFX_LASER,
    SFX_HURT,
    SFX_PICKUP,
    SFX_SELECT,
    SFX_JUMP,
    SFX_BOSS_ROAR,
    SFX_VOX_WELCOME,
    SFX_VOX_LAUGH,
    SFX_VOX_XMEN,
    SFX_VOX_KO,
    SFX_VOX_NICE,
    SFX_VOX_NAME,                   /* + HERO_*: six names */
    SFX_COUNT = SFX_VOX_NAME + 6
};

/* Songs of the arcade, in the order of SONGS in tools/convert_audio.py */
enum {
    BGM_TITLE = 0, BGM_INTRO, BGM_SELECT,
    BGM_STAGE1, BGM_STAGE2, BGM_STAGE3, BGM_STAGE4, BGM_STAGE5, BGM_STAGE6, BGM_STAGE7, BGM_STAGE8,
    BGM_BOSS, BGM_CLEAR, BGM_ENDING,
    BGM_NONE = 255
};

void audio_init(void);
void sfx_play(uint8_t sfx_id, uint8_t prio);
void bgm_play(uint8_t track_id);
void bgm_stop(void);
uint8_t bgm_playing(void);       /* BGM_NONE when a song that plays once is over */
void audio_update(void);

#endif
