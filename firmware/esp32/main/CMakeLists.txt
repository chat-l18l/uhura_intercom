set(UHURA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")

idf_component_register(
    SRCS
        "${UHURA_ROOT}/src/platform/esp32/main_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/bringup_b2_esp32.c"
        "${UHURA_ROOT}/src/platform/esp32/bringup_b3_capture.c"
        "${UHURA_ROOT}/src/platform/esp32/bringup_b4_network.c"
        "${UHURA_ROOT}/src/platform/esp32/bringup_b4_intercom.c"
        "${UHURA_ROOT}/src/platform/esp32/bringup_b5_panel.c"
    INCLUDE_DIRS
        "${UHURA_ROOT}/include"
    REQUIRES
        uhura_core
        uhura_esp32_hal
        esp_psram
        esp_timer
        esp_hw_support
        spi_flash
        esp_driver_gpio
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
