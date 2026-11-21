#include "log_forward.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define RING_BYTES (8U * 1024U)

static vprintf_like_t   s_uart_vprintf;
static RingbufHandle_t  s_ring;
static volatile bool    s_is_enabled;

static int log_hook(const char *format, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int printed = s_uart_vprintf(format, args);

    /* NimBLE lines are not forwarded: sending them over BLE makes new ones. */
    if (s_is_enabled && (xPortInIsrContext() == pdFALSE) && (strstr(format, "NimBLE") == NULL)) {
        char line[LOG_FORWARD_LINE_MAX_CHARS];
        int  len = vsnprintf(line, sizeof(line), format, copy);
        if (len > 0) {
            size_t size = ((size_t)len < sizeof(line)) ? (size_t)len : (sizeof(line) - 1U);
            /* No wait: when the PC reads too slowly, lines are dropped, never the caller delayed. */
            (void)xRingbufferSend(s_ring, line, size, 0U);
        }
    }
    va_end(copy);
    return printed;
}

bool LogForward_Start(void)
{
    s_ring = xRingbufferCreate(RING_BYTES, RINGBUF_TYPE_NOSPLIT);
    if (s_ring == NULL) {
        return false;
    }
    s_uart_vprintf = esp_log_set_vprintf(log_hook);
    return true;
}

void LogForward_SetEnabled(bool is_enabled)
{
    s_is_enabled = is_enabled;
}

size_t LogForward_TakeLine(char *line, size_t line_size)
{
    size_t item_size = 0U;
    char  *item      = xRingbufferReceive(s_ring, &item_size, 0U);
    if (item == NULL) {
        return 0U;
    }
    size_t len = (item_size < line_size) ? item_size : line_size;
    memcpy(line, item, len);
    vRingbufferReturnItem(s_ring, item);
    return len;
}
