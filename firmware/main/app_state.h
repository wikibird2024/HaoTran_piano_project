#ifndef APP_STATE_H
#define APP_STATE_H

#include "key_logic.h"
#include "note_router.h"
#include "settings.h"

#include <stdbool.h>
#include <stddef.h>

/* Owns the one live copy of the settings (behind a mutex) and tells the
   modules when they change. Any task may call these functions. */

typedef void (*app_state_listener_t)(const settings_t *settings);

/* Loads the saved settings (or defaults). Call once, first. */
void AppState_Init(void);

void AppState_GetSettings(settings_t *settings);

/* Applies a JSON change (PC app or screen), saves it, tells the listeners.
   On a bad value nothing changes and error_text says why. */
bool AppState_ApplySettingsJson(const char *json_text, size_t json_len, char *error_text, size_t error_size);

/* Listeners run in the caller's task, after the save, without the lock. */
void AppState_AddListener(app_state_listener_t listener);

void AppState_ToKeyLogicConfig(const settings_t *settings, key_logic_config_t *config);
void AppState_ToRouterConfig(const settings_t *settings, note_router_config_t *config);

#endif /* APP_STATE_H */
