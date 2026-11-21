#include "router_task.h"

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define ROUTER_QUEUE_LENGTH   128U
#define ROUTER_TASK_STACK     4096U
#define ROUTER_TASK_PRIORITY  (configMAX_PRIORITIES - 2U)
#define ROUTER_TASK_CORE      1
#define ROUTER_WAIT_MS        ROUTER_STUCK_CHECK_MS /* wakes at least this often: stuck check + watchdog */
#define OUTPUTS_MAX           4U
#define WATCHERS_MAX          3U

static const char *TAG = "router";

typedef struct {
    router_midi_output_t send;
    bool                 is_sound_engine;
} output_t;

static QueueHandle_t        s_queue;
static output_t             s_outputs[OUTPUTS_MAX];
static uint32_t             s_output_count;
static router_key_watcher_t s_watchers[WATCHERS_MAX];
static uint64_t           (*s_get_pressed_keys)(void);
static uint32_t             s_watcher_count;

/* Counters: written by the router task (and Post for dropped), read by any. */
static portMUX_TYPE   s_lock = portMUX_INITIALIZER_UNLOCKED;
static router_stats_t s_stats;

static void send_to_outputs(const midi_message_t *messages, size_t count, bool is_sound_only)
{
    if (count == 0U) {
        return;
    }
    for (uint32_t i = 0U; i < s_output_count; i++) {
        if (!is_sound_only || s_outputs[i].is_sound_engine) {
            s_outputs[i].send(messages, count);
        }
    }
    portENTER_CRITICAL(&s_lock);
    s_stats.message_count += (uint32_t)count;
    portEXIT_CRITICAL(&s_lock);
}

static void handle_input(const router_input_t *input)
{
    midi_message_t messages[NOTE_ROUTER_MESSAGES_MAX];
    size_t         count = 0U;

    switch (input->type) {
        case ROUTER_INPUT_KEY:
            count = NoteRouter_HandleKey(&input->key, messages, NOTE_ROUTER_MESSAGES_MAX);
            send_to_outputs(messages, count, false);
            for (uint32_t i = 0U; i < s_watcher_count; i++) {
                /* After HandleKey: a press shows the note it started, a release -1. */
                int16_t note = input->key.is_pressed ? NoteRouter_SoundingNote(input->key.key_index) : -1;
                s_watchers[i](&input->key, note);
            }
            break;
        case ROUTER_INPUT_PEDAL:
            count = NoteRouter_HandlePedal(input->is_pedal_pressed, messages, NOTE_ROUTER_MESSAGES_MAX);
            send_to_outputs(messages, count, false);
            break;
        case ROUTER_INPUT_PLAY_NOTE:
            send_to_outputs(&input->midi, 1U, true);
            break;
        case ROUTER_INPUT_CONFIG: {
            note_router_config_t current;
            NoteRouter_GetConfig(&current);
            if (current.channel != input->config.channel) {
                /* Held notes and the pedal live on the old channel: end them there first. */
                count = NoteRouter_AllNotesOff(messages, NOTE_ROUTER_MESSAGES_MAX);
                send_to_outputs(messages, count, false);
            }
            NoteRouter_SetConfig(&input->config);
            break;
        }
        case ROUTER_INPUT_ALL_NOTES_OFF:
        default:
            count = NoteRouter_AllNotesOff(messages, NOTE_ROUTER_MESSAGES_MAX);
            send_to_outputs(messages, count, false);
            break;
    }
}

/* Ends notes whose key is no longer held (a release that was dropped). */
static void end_stuck_notes(void)
{
    if (s_get_pressed_keys == NULL) {
        return;
    }
    uint64_t pressed = s_get_pressed_keys();
    for (uint32_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        if ((NoteRouter_SoundingNote((uint8_t)key_index) >= 0) && (((pressed >> key_index) & 1ULL) == 0ULL)) {
            router_input_t release = {.type = ROUTER_INPUT_KEY};
            release.key.key_index  = (uint8_t)key_index;
            release.key.is_pressed = false;
            handle_input(&release);
            portENTER_CRITICAL(&s_lock);
            s_stats.stuck_note_count++;
            portEXIT_CRITICAL(&s_lock);
        }
    }
}

static void router_task(void *context)
{
    (void)context;
    (void)esp_task_wdt_add(NULL);
    TickType_t last_check = xTaskGetTickCount();
    for (;;) {
        router_input_t input;
        if (xQueueReceive(s_queue, &input, pdMS_TO_TICKS(ROUTER_WAIT_MS)) == pdTRUE) {
            handle_input(&input);
            portENTER_CRITICAL(&s_lock);
            s_stats.input_count++;
            portEXIT_CRITICAL(&s_lock);
        }
        if ((xTaskGetTickCount() - last_check) >= pdMS_TO_TICKS(ROUTER_STUCK_CHECK_MS)) {
            last_check = xTaskGetTickCount();
            end_stuck_notes();
        }
        (void)esp_task_wdt_reset();
    }
}

bool RouterTask_Start(const note_router_config_t *config, uint64_t (*get_pressed_keys)(void))
{
    s_get_pressed_keys = get_pressed_keys;
    NoteRouter_Init(config);
    s_queue = xQueueCreate(ROUTER_QUEUE_LENGTH, sizeof(router_input_t));
    if (s_queue == NULL) {
        return false;
    }
    if (xTaskCreatePinnedToCore(router_task, "router", ROUTER_TASK_STACK, NULL, ROUTER_TASK_PRIORITY, NULL, ROUTER_TASK_CORE) !=
        pdPASS) {
        return false;
    }
    ESP_LOGI(TAG, "started with %lu outputs", (unsigned long)s_output_count);
    return true;
}

void RouterTask_AddOutput(router_midi_output_t output, bool is_sound_engine)
{
    if (s_output_count < OUTPUTS_MAX) {
        s_outputs[s_output_count] = (output_t){.send = output, .is_sound_engine = is_sound_engine};
        s_output_count++;
    }
}

void RouterTask_AddKeyWatcher(router_key_watcher_t watcher)
{
    if (s_watcher_count < WATCHERS_MAX) {
        s_watchers[s_watcher_count] = watcher;
        s_watcher_count++;
    }
}

bool RouterTask_Post(const router_input_t *input)
{
    if ((s_queue != NULL) && (xQueueSend(s_queue, input, 0U) == pdTRUE)) {
        return true;
    }
    portENTER_CRITICAL(&s_lock);
    s_stats.dropped_input_count++;
    portEXIT_CRITICAL(&s_lock);
    return false;
}

bool RouterTask_PostWait(const router_input_t *input, uint32_t wait_ms)
{
    if ((s_queue != NULL) && (xQueueSend(s_queue, input, pdMS_TO_TICKS(wait_ms)) == pdTRUE)) {
        return true;
    }
    portENTER_CRITICAL(&s_lock);
    s_stats.dropped_input_count++;
    portEXIT_CRITICAL(&s_lock);
    return false;
}

void RouterTask_GetStats(router_stats_t *stats)
{
    portENTER_CRITICAL(&s_lock);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_lock);
}
