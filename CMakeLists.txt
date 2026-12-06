cmake_minimum_required(VERSION 3.25)

project(uhura_intercom
    VERSION 0.1.0
    DESCRIPTION "Embedded-grade C23 Opus UDP Intercom (Linux, ESP32 & Windows 11)"
    LANGUAGES C
)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(UHURA_BUILD_APP "Build the platform intercom executable" ON)
option(UHURA_BUILD_SERVER "Build the Linux epoll Switchboard daemon" ON)
option(UHURA_BUILD_TESTS "Build deterministic core unit tests" ON)

# Strict NASA Power of 10 / Embedded C23 compiler warnings
add_library(uhura_strict_warnings INTERFACE)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(uhura_strict_warnings INTERFACE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wconversion
        -Wsign-conversion
        -Wshadow
        -Wundef
        -Wstrict-prototypes
        -Wmissing-prototypes
        -Wvla
        -fno-common
    )
endif()

# ---------------------------------------------------------------------------
# Pure Protocol, Crypto & Switchboard Core (0 external libs — powers VPS server!)
# ---------------------------------------------------------------------------
add_library(uhura_monocypher STATIC
    src/core/crypto/monocypher.c
)
target_include_directories(uhura_monocypher
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/core/crypto
)

add_library(uhura_proto_core STATIC
    src/core/types.c
    src/core/crypto_identity.c
    src/core/lan_beacon.c
    src/core/switchboard_proto.c
    src/core/switchboard_engine.c
    src/core/wire_proto.c
    src/core/wire_crypto.c
    src/core/node_config.c
    src/core/panel_map.c
    src/core/panel_input.c
    src/core/panel_leds.c
    src/core/talk_arbiter.c
    src/core/panel_gesture.c
)
target_include_directories(uhura_proto_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(uhura_proto_core
    PRIVATE
        uhura_monocypher
        uhura_strict_warnings
)

# ---------------------------------------------------------------------------
# Audio & Opus Intercom Core (only required when building clients or tests)
# ---------------------------------------------------------------------------
if(UHURA_BUILD_APP OR UHURA_BUILD_TESTS)
    if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
        include(FetchContent)
        set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
        set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
        set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
        set(OPUS_FORTIFY_SOURCE OFF CACHE BOOL "" FORCE)
        set(OPUS_STACK_PROTECTOR OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            opus_static
            URL https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        FetchContent_MakeAvailable(opus_static)
        set(UHURA_OPUS_TARGET Opus::opus)
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
        set(UHURA_OPUS_TARGET PkgConfig::OPUS)
    endif()

    add_library(uhura_core STATIC
        src/core/audio_dsp.c
        src/core/spsc_pcm_ring.c
        src/core/opus_codec.c
        src/core/jitter_buffer.c
        src/core/duplex_gate.c
        src/core/tone_synth.c
        src/core/pcm_meter.c
        src/core/loopback_recorder.c
        src/core/discovery_engine.c
        src/core/intercom_core.c
        src/core/rx_talk_tracker.c
        src/core/message_inbox.c
        src/core/message_player.c
        src/core/message_service.c
        src/core/switchboard_client.c
    )

    target_include_directories(uhura_core
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
        target_include_directories(uhura_core SYSTEM PUBLIC ${opus_static_SOURCE_DIR}/include)
    endif()

    target_link_libraries(uhura_core
        PUBLIC
            uhura_proto_core
            ${UHURA_OPUS_TARGET}
        PRIVATE
            uhura_monocypher
            uhura_strict_warnings
    )
endif()

# ---------------------------------------------------------------------------
# Platform 1: Thin Linux Adapter & CLI Executable (ALSA + POSIX UDP)
# ---------------------------------------------------------------------------
if(UHURA_BUILD_APP AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
    find_package(Threads REQUIRED)

    add_executable(uhura
        src/platform/linux/identity_linux.c
        src/platform/linux/net_udp.c
        src/platform/linux/audio_alsa.c
        src/platform/linux/control_cli.c
        src/platform/linux/main_linux.c
    )

    target_compile_definitions(uhura PRIVATE
        _POSIX_C_SOURCE=200809L
        _DEFAULT_SOURCE
    )

    target_include_directories(uhura
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(uhura
        PRIVATE
            uhura_core
            PkgConfig::ALSA
            Threads::Threads
            uhura_strict_warnings
    )
endif()

# ---------------------------------------------------------------------------
# Platform 1b: Headless Linux Switchboard Server (epoll + timerfd + signalfd)
# Zero ALSA / pthread / OpenSSL dependencies — builds cleanly on bare VPS!
# ---------------------------------------------------------------------------
if(UHURA_BUILD_SERVER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(uhura-switchboard
        src/platform/linux_server/main_switchboard.c
    )

    target_compile_definitions(uhura-switchboard PRIVATE
        _POSIX_C_SOURCE=200809L
        _DEFAULT_SOURCE
    )

    target_include_directories(uhura-switchboard
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(uhura-switchboard
        PRIVATE
            uhura_proto_core
            uhura_strict_warnings
    )
endif()

# ---------------------------------------------------------------------------
# Platform 2: Thin Windows 11 Native Standalone GUI Executable (uhura.exe)
# Zero external DLLs (-static), 4 MB stack headroom, Win32 + WinMM + Winsock2
# ---------------------------------------------------------------------------
if(UHURA_BUILD_APP AND CMAKE_SYSTEM_NAME STREQUAL "Windows")
    add_executable(uhura WIN32
        src/platform/win32/identity_win32.c
        src/platform/win32/net_winsock.c
        src/platform/win32/audio_winmm.c
        src/platform/win32/main_win32.c
        src/platform/win32/uhura.rc
    )

    set_source_files_properties(
        src/platform/win32/uhura.rc
        PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win32/uhura.manifest"
    )

    target_compile_definitions(uhura PRIVATE
        WIN32_LEAN_AND_MEAN
        _WIN32_WINNT=0x0A00
        _WIN32_IE=0x0A00
    )

    target_include_directories(uhura
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_options(uhura PRIVATE
        -static
        -Wl,--stack,4194304
    )

    target_link_libraries(uhura
        PRIVATE
            uhura_core
            ws2_32
            iphlpapi
            bcrypt
            winmm
            gdi32
            user32
            shell32
            uhura_strict_warnings
    )
endif()

# ---------------------------------------------------------------------------
# Deterministic Core Unit Tests (compile & run on both Linux and Windows!)
# ---------------------------------------------------------------------------
if(UHURA_BUILD_TESTS)
    enable_testing()

    function(uhura_add_test test_name test_src)
        add_executable(${test_name} ${test_src})
        target_link_libraries(${test_name}
            PRIVATE
                uhura_core
                uhura_strict_warnings
        )
        if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
            target_link_options(${test_name} PRIVATE -static -Wl,--stack,4194304)
        endif()
        add_test(NAME ${test_name} COMMAND ${test_name})
    endfunction()

    uhura_add_test(test_wire_proto        tests/test_wire_proto.c)
    uhura_add_test(test_crypto_beacon     tests/test_crypto_beacon.c)
    uhura_add_test(test_wire_crypto        tests/test_wire_crypto.c)
    uhura_add_test(test_switchboard        tests/test_switchboard.c)
    uhura_add_test(test_switchboard_client tests/test_switchboard_client.c)
    uhura_add_test(test_spsc_pcm_ring      tests/test_spsc_pcm_ring.c)
    uhura_add_test(test_jitter_buffer     tests/test_jitter_buffer.c)
    uhura_add_test(test_opus_codec        tests/test_opus_codec.c)
    uhura_add_test(test_audio_dsp         tests/test_audio_dsp.c)
    uhura_add_test(test_intercom_loopback tests/test_intercom_loopback.c)
    uhura_add_test(test_care_listen       tests/test_care_listen.c)
    uhura_add_test(test_tas5805m_regs     tests/test_tas5805m_regs.c)
    uhura_add_test(test_tone_synth        tests/test_tone_synth.c)
    uhura_add_test(test_duplex_chime      tests/test_duplex_chime.c)
    uhura_add_test(test_i2s_pcm_convert   tests/test_i2s_pcm_convert.c)
    uhura_add_test(test_pcm_meter         tests/test_pcm_meter.c)
    uhura_add_test(test_loopback_recorder tests/test_loopback_recorder.c)
    uhura_add_test(test_node_config       tests/test_node_config.c)
    uhura_add_test(test_discovery_engine  tests/test_discovery_engine.c)
    uhura_add_test(test_panel_map         tests/test_panel_map.c)
    uhura_add_test(test_panel_input       tests/test_panel_input.c)
    uhura_add_test(test_panel_leds        tests/test_panel_leds.c)
    uhura_add_test(test_talk_arbiter      tests/test_talk_arbiter.c)
    uhura_add_test(test_rx_talk_tracker   tests/test_rx_talk_tracker.c)
    uhura_add_test(test_message_inbox     tests/test_message_inbox.c)
    uhura_add_test(test_message_player    tests/test_message_player.c)
    uhura_add_test(test_panel_gesture     tests/test_panel_gesture.c)
    uhura_add_test(test_message_service   tests/test_message_service.c)
endif()
