#include "sound_engine.h"

#include "amy.h"
#include "amy_midi.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define PIANO_SYNTH        1U /* AMY synth that MIDI channel 1 plays */
#define PIANO_VOICES       8U /* ⚪ measure on the board; AMY's piano uses ~21 oscillators per voice */
#define AMY_MAX_OSCS       250U
#define VOLUME_FULL        1.0f /* AMY bus volume at 100 % ⚪ tune with the real speaker */
#define PERCENT_FULL       100.0f
#define FADE_STEPS         10U
#define FADE_STEP_MS       20U
#define AMP_SETTLE_MS      10U
#define LOCK_WAIT_MS       20U
#define CHANNEL_MASK       0x0FU
#define STATUS_MASK        0xF0U
#define BANK_SELECT_MSB    0U
#define BANK_SELECT_LSB    32U

static const char *TAG = "sound";

static SemaphoreHandle_t s_lock; /* one of our tasks at a time talks to AMY */
static bool              s_is_running;
static int8_t            s_amp_gpio = -1;
static uint8_t           s_volume_percent;
static uint8_t           s_volume_max_percent;
static uint16_t          s_patch;

static bool lock_engine(void)
{
    return s_is_running && (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) == pdTRUE);
}

static void unlock_engine(void)
{
    (void)xSemaphoreGive(s_lock);
}

/* Call with the lock held. */
static void send_volume(float volume)
{
    amy_event event = amy_default_event();
    event.volume    = volume;
    amy_add_event(&event);
}

/* Call with the lock held. */
static void set_up_piano_synth(uint16_t patch)
{
    amy_event event    = amy_default_event();
    event.synth        = PIANO_SYNTH;
    event.patch_number = patch;
    event.num_voices   = PIANO_VOICES;
    amy_add_event(&event);
}

static float volume_for_percent(uint8_t percent)
{
    if (percent > s_volume_max_percent) {
        percent = s_volume_max_percent;
    }
    return ((float)percent / PERCENT_FULL) * VOLUME_FULL;
}

void SoundEngine_HoldAmpOff(int8_t amp_enable_gpio)
{
    s_amp_gpio = amp_enable_gpio;
    if (amp_enable_gpio < 0) {
        return;
    }
    gpio_config_t pin_config = {
        .pin_bit_mask = 1ULL << (uint32_t)amp_enable_gpio,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&pin_config);
    (void)gpio_set_level((gpio_num_t)amp_enable_gpio, 0U);
}

bool SoundEngine_Start(const sound_engine_config_t *config)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return false;
    }
    SoundEngine_HoldAmpOff(config->amp_enable_gpio);
    s_volume_max_percent = config->volume_max_percent;
    s_volume_percent     = config->volume_percent;
    s_patch              = config->patch;

    amy_config_t amy_config            = amy_default_config();
    amy_config.audio                   = AMY_AUDIO_IS_I2S;
    amy_config.midi                    = AMY_MIDI_IS_NONE; /* MIDI comes from our router */
    amy_config.i2s_bclk                = config->bclk_gpio;
    amy_config.i2s_lrc                 = config->ws_gpio;
    amy_config.i2s_dout                = config->dout_gpio;
    amy_config.i2s_din                 = -1;
    amy_config.i2s_mclk                = -1; /* MAX98357A makes its own clock */
    amy_config.features.default_synths = 0;
    amy_config.features.startup_bleep  = 0;
    amy_config.platform.multicore      = 1;
    amy_config.platform.multithread    = 1;
    amy_config.max_oscs                = AMY_MAX_OSCS;
    /* Big, rarely touched tables in PSRAM; audio blocks stay in fast RAM. */
    amy_config.ram_caps_events = MALLOC_CAP_SPIRAM;
    amy_config.ram_caps_synth  = MALLOC_CAP_SPIRAM;
    amy_config.ram_caps_sysex  = MALLOC_CAP_SPIRAM;
    amy_config.ram_caps_delay  = MALLOC_CAP_SPIRAM;
    amy_config.ram_caps_sample = MALLOC_CAP_SPIRAM;
    amy_start(amy_config);
    s_is_running = true;

    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    set_up_piano_synth(s_patch);
    send_volume(0.0f); /* silent until SetAmpEnabled fades in */
    unlock_engine();
    ESP_LOGI(TAG, "AMY started: patch %u, %u voices", s_patch, PIANO_VOICES);
    return true;
}

void SoundEngine_HandleMidi(const midi_message_t *message)
{
    /* The sound is picked in the settings only: a DAW or any nearby BLE MIDI
       device must not swap the piano patch away. */
    uint8_t status = message->bytes[0] & STATUS_MASK;
    if ((status == MIDI_STATUS_PROGRAM_CHANGE) ||
        ((status == MIDI_STATUS_CONTROL_CHANGE) &&
         ((message->bytes[1] == BANK_SELECT_MSB) || (message->bytes[1] == BANK_SELECT_LSB)))) {
        return;
    }
    if (!lock_engine()) {
        return;
    }
    /* The piano synth always listens on channel 1, whatever channel the
       player picked for USB / BLE. */
    uint8_t bytes[3] = {(uint8_t)(message->bytes[0] & (uint8_t)~CHANNEL_MASK), message->bytes[1], message->bytes[2]};
    convert_midi_bytes_to_messages(bytes, message->len, 1U);
    unlock_engine();
}

void SoundEngine_AllNotesOff(void)
{
    if (!lock_engine()) {
        return;
    }
    amy_event event = amy_default_event();
    event.reset_osc = RESET_ALL_NOTES;
    amy_add_event(&event);
    unlock_engine();
}

void SoundEngine_SetVolume(uint8_t volume_percent, uint8_t volume_max_percent)
{
    if (!lock_engine()) {
        return;
    }
    s_volume_max_percent = volume_max_percent;
    s_volume_percent     = volume_percent;
    send_volume(volume_for_percent(volume_percent));
    unlock_engine();
}

void SoundEngine_SetPatch(uint16_t patch)
{
    if (!lock_engine()) {
        return;
    }
    if (patch != s_patch) {
        s_patch = patch;
        set_up_piano_synth(patch);
    }
    unlock_engine();
}

void SoundEngine_SetAmpEnabled(bool is_enabled)
{
    if (!is_enabled || !s_is_running) {
        if (s_amp_gpio >= 0) {
            (void)gpio_set_level((gpio_num_t)s_amp_gpio, 0U);
        }
        return;
    }
    if (s_amp_gpio >= 0) {
        (void)gpio_set_level((gpio_num_t)s_amp_gpio, 1U);
    }
    vTaskDelay(pdMS_TO_TICKS(AMP_SETTLE_MS));
    float target = volume_for_percent(s_volume_percent);
    for (uint32_t step = 1U; step <= FADE_STEPS; step++) {
        if (lock_engine()) {
            send_volume(target * ((float)step / (float)FADE_STEPS));
            unlock_engine();
        }
        vTaskDelay(pdMS_TO_TICKS(FADE_STEP_MS));
    }
}

void SoundEngine_GetStats(sound_stats_t *stats)
{
    stats->is_running          = s_is_running;
    stats->voice_count         = s_is_running ? PIANO_VOICES : 0U;
    stats->render_load_percent = s_is_running ? (uint8_t)(amy_get_render_load() * PERCENT_FULL) : 0U;
    stats->out_of_memory_count = s_is_running ? amy_get_oom_count() : 0U;
}
