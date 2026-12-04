set(UHURA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../..")

if(CONFIG_UHURA_BOARD_CUSTOM_PROTO)
    set(UHURA_ACTIVE_BOARD_SRC "${UHURA_ROOT}/src/platform/esp32/boards/board_uhura_custom_proto.c")
else()
    set(UHURA_ACTIVE_BOARD_SRC "${UHURA_ROOT}/src/platform/esp32/boards/board_louder_esp32_h9.c")
endif()

idf_component_register(
    SRCS
        "${UHURA_ACTIVE_BOARD_SRC}"
        "${UHURA_ROOT}/src/platform/esp32/board_safe_boot.c"
        "${UHURA_ROOT}/src/platform/esp32/power_sense_esp32.c"
    INCLUDE_DIRS
        "${UHURA_ROOT}/include"
    REQUIRES
        uhura_core
        esp_driver_gpio
        esp_adc
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu23
    -Wall
    -Wextra
    -Werror
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wstrict-prototypes
    -Wmissing-prototypes
    -Wvla
    -fno-common
)
