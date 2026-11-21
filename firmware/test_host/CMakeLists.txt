# Unit tests of the pure C core, built for the PC with the host compiler.
#   just test-host
cmake_minimum_required(VERSION 3.16)
project(piano_host_tests C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT IDF_PATH)
    set(IDF_PATH "$ENV{HOME}/esp/esp-idf-v5.5.1")
endif()
set(UNITY_DIR "${IDF_PATH}/components/unity/unity/src")
set(CJSON_DIR "${IDF_PATH}/components/json/cJSON")
set(COMPONENTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../components")
set(VECTORS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../protocol/test_vectors.json")

foreach(required_dir ${UNITY_DIR} ${CJSON_DIR})
    if(NOT EXISTS ${required_dir})
        message(FATAL_ERROR "Not found: ${required_dir}. Pass -DIDF_PATH=<esp-idf folder>.")
    endif()
endforeach()

# Outside code: built without our warning rules.
add_library(unity STATIC "${UNITY_DIR}/unity.c")
target_include_directories(unity PUBLIC "${UNITY_DIR}")
add_library(cjson STATIC "${CJSON_DIR}/cJSON.c")
target_include_directories(cjson PUBLIC "${CJSON_DIR}")

set(SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)

add_library(piano_core STATIC
    "${COMPONENTS_DIR}/key_logic/key_logic.c"
    "${COMPONENTS_DIR}/note_router/note_router.c"
    "${COMPONENTS_DIR}/link_protocol/link_protocol.c"
    "${COMPONENTS_DIR}/power_monitor/power_logic.c"
    "${COMPONENTS_DIR}/settings/settings_json.c"
    "${COMPONENTS_DIR}/link_ble/ble_midi_packet.c"
)
target_include_directories(piano_core PUBLIC
    "${COMPONENTS_DIR}/key_logic/include"
    "${COMPONENTS_DIR}/note_router/include"
    "${COMPONENTS_DIR}/link_protocol/include"
    "${COMPONENTS_DIR}/power_monitor/include"
    "${COMPONENTS_DIR}/settings/include"
    "${COMPONENTS_DIR}/link_ble/include"
)
target_compile_options(piano_core PRIVATE -Wall -Wextra -Wconversion -Wno-sign-conversion -Werror ${SANITIZE_FLAGS})
target_link_libraries(piano_core PUBLIC cjson m ${SANITIZE_FLAGS})

enable_testing()
foreach(test_name key_logic note_router link_protocol power_logic settings_json ble_midi_packet)
    add_executable(test_${test_name} "test_${test_name}.c")
    target_compile_options(test_${test_name} PRIVATE -Wall -Wextra -Werror ${SANITIZE_FLAGS})
    target_compile_definitions(test_${test_name} PRIVATE TEST_VECTORS_PATH="${VECTORS_PATH}")
    target_link_libraries(test_${test_name} PRIVATE piano_core unity ${SANITIZE_FLAGS})
    add_test(NAME ${test_name} COMMAND test_${test_name})
endforeach()
