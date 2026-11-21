# AMY synth (MIT, github.com/shorepine/amy), fetched by `just fetch-amy`
# into amy/ at a pinned commit. Only the engine files are built: its own
# USB device code would fight our TinyUSB use, the rest is for desktops.
set(AMY_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/amy/src")
if(NOT EXISTS "${AMY_SRC_DIR}/amy.h")
    message(FATAL_ERROR "AMY sources missing: run `just fetch-amy` in the repo root")
endif()

file(GLOB AMY_SOURCES "${AMY_SRC_DIR}/*.c")
foreach(not_used amy-example.c amy-message.c amy-piano.c libminiaudio-audio.c pyamy.c usb.c linux_midi.c)
    list(REMOVE_ITEM AMY_SOURCES "${AMY_SRC_DIR}/${not_used}")
endforeach()

idf_component_register(SRCS ${AMY_SOURCES}
                       INCLUDE_DIRS "amy/src"
                       REQUIRES esp_driver_i2s esp_driver_uart esp_driver_gpio esp_driver_i2c esp_timer heap)

# Below our key scanner (24) and router (23), so the synth can never delay
# a key scan. ESP-IDF has 25 priorities (0..24).
target_compile_definitions(${COMPONENT_LIB} PUBLIC AMY_RENDER_TASK_PRIORITY=22 AMY_FILL_BUFFER_TASK_PRIORITY=22)
# Outside code: build it as it comes, without our warning rules.
target_compile_options(${COMPONENT_LIB} PRIVATE -w -Wno-error)
