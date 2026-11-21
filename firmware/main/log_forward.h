#ifndef LOG_FORWARD_H
#define LOG_FORWARD_H

#include <stdbool.h>
#include <stddef.h>

/* Copies every ESP_LOG line into a ring buffer, so the link task can send
   it to the PC app. The UART console still gets every line. */

#define LOG_FORWARD_LINE_MAX_CHARS 200U

bool LogForward_Start(void);

/* Only fill the buffer while a PC is connected (saves CPU when not). */
void LogForward_SetEnabled(bool is_enabled);

/* Copies the oldest line into line (no end zero needed by the caller: the
   length is returned). Returns 0 when there is none. Link task only. */
size_t LogForward_TakeLine(char *line, size_t line_size);

#endif /* LOG_FORWARD_H */
