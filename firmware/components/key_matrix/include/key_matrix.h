#ifndef KEY_MATRIX_H
#define KEY_MATRIX_H

#include "key_logic.h"

#include <stdbool.h>
#include <stdint.h>

/* Scans the old keybed matrix on a fixed timer and turns it into key events
   (through key_logic). Runs one task pinned to core 1 at top priority. The
   event callbacks run in that task: they must not block (queue send with no
   wait). */

#define KEY_MATRIX_DRIVE_LINES     8U
#define KEY_MATRIX_SENSE_LINES_MAX 16U
#define KEY_MATRIX_SELECT_PINS     3U /* 74HC138 A0..A2 */
#define KEY_MATRIX_NO_PIN          (-1)

typedef enum {
    KEY_MATRIX_BACKEND_SHIFT_REGISTER = 0, /* 74HC138 drives, 2 x 74HC165 read over SPI */
    KEY_MATRIX_BACKEND_DIRECT_GPIO,        /* bench test: every line on its own GPIO */
    KEY_MATRIX_BACKEND_FAKE,               /* no keybed: plays a test pattern */
} key_matrix_backend_t;

typedef struct {
    key_matrix_backend_t backend;
    uint32_t             scan_period_us;
    uint32_t             settle_us;        /* wait after selecting a drive line */
    uint8_t              sense_line_count; /* direct GPIO: pins in sense_gpio; shift register: always 16 */
    int8_t               select_gpio[KEY_MATRIX_SELECT_PINS];
    int8_t               latch_gpio;  /* 74HC165 PL, active low */
    int8_t               clock_gpio;  /* 74HC165 CP = SPI clock */
    int8_t               serial_gpio; /* 74HC165 Q7 = SPI MISO */
    int8_t               drive_gpio[KEY_MATRIX_DRIVE_LINES];
    int8_t               sense_gpio[KEY_MATRIX_SENSE_LINES_MAX];
    int8_t               pedal_gpio; /* KEY_MATRIX_NO_PIN if none */
    key_logic_config_t   logic;
    void (*on_key_event)(const key_event_t *event);
    void (*on_pedal_change)(bool is_pressed);
} key_matrix_config_t;

typedef struct {
    uint32_t scan_count;
    uint32_t last_scan_us; /* time one scan took */
    uint32_t max_scan_us;
    uint32_t late_scan_count; /* a scan started after the next tick was due */
} key_matrix_stats_t;

/* Sets up the pins and starts scanning. Returns false if a pin or the timer
   could not be set up (then nothing runs). */
bool KeyMatrix_Start(const key_matrix_config_t *config);

/* Thread safe. The new config is taken at the start of the next scan. */
void KeyMatrix_SetLogicConfig(const key_logic_config_t *logic);

/* Thread safe. */
void     KeyMatrix_GetStats(key_matrix_stats_t *stats);
uint64_t KeyMatrix_GetPressedKeys(void);
bool     KeyMatrix_IsRunning(void);

#endif /* KEY_MATRIX_H */
