#ifndef SOUND_ENGINE_H
#define SOUND_ENGINE_H

#include "note_router.h"

#include <stdbool.h>
#include <stdint.h>

/* Built-in sound: AMY synth -> I2S -> MAX98357A amp -> the old speaker.
   Every function is thread safe and safe to call when sound is disabled
   or failed to start (then it does nothing). The engine is hidden behind
   this file, so AMY can be swapped if its piano polyphony is too low. */

#define SOUND_ENGINE_PIANO_PATCH 256U /* AMY "dpwe piano" */

typedef struct {
    int8_t   bclk_gpio;
    int8_t   ws_gpio;
    int8_t   dout_gpio;
    int8_t   amp_enable_gpio; /* MAX98357A SD pin: low = amp off */
    uint8_t  volume_percent;
    uint8_t  volume_max_percent;
    uint16_t patch;
} sound_engine_config_t;

typedef struct {
    bool     is_running;
    uint8_t  render_load_percent; /* share of each audio block spent rendering */
    uint16_t voice_count;         /* voices given to the piano synth */
    uint32_t out_of_memory_count;
} sound_stats_t;

/* First thing at boot: amp pin low, so there is no pop or hiss. */
void SoundEngine_HoldAmpOff(int8_t amp_enable_gpio);

/* Starts AMY with the amp still off. Call SoundEngine_SetAmpEnabled(true)
   once the rest of the system is up. */
bool SoundEngine_Start(const sound_engine_config_t *config);

void SoundEngine_HandleMidi(const midi_message_t *message);
void SoundEngine_AllNotesOff(void);
void SoundEngine_SetVolume(uint8_t volume_percent, uint8_t volume_max_percent);
void SoundEngine_SetPatch(uint16_t patch);

/* Fades in when turning on; off is at once (fault or shutdown). */
void SoundEngine_SetAmpEnabled(bool is_enabled);

void SoundEngine_GetStats(sound_stats_t *stats);

#endif /* SOUND_ENGINE_H */
