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
        "${UHURA_ROOT}/src/platform/esp32/i2c_bus_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/audio_i2s_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/amp_tas5805m.c"
        "${UHURA_ROOT}/src/platform/esp32/console_uart_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/identity_nvs_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/net_wifi_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/net_udp_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/expander_mcp23017_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/led_strip_esp32.c"
    INCLUDE_DIRS
        "${UHURA_ROOT}/include"
    REQUIRES
        uhura_core
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_i2s
        esp_driver_rmt
        esp_driver_uart
        nvs_flash
        esp_partition
        bootloader_support
        esp_wifi
        esp_netif
        lwip
        esp_event
        esp_timer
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
