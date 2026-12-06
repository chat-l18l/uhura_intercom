set(UHURA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../..")

idf_component_register(
    SRCS
        "${UHURA_ROOT}/src/core/crypto/monocypher.c"
        "${UHURA_ROOT}/src/core/types.c"
        "${UHURA_ROOT}/src/core/crypto_identity.c"
        "${UHURA_ROOT}/src/core/lan_beacon.c"
        "${UHURA_ROOT}/src/core/switchboard_proto.c"
        "${UHURA_ROOT}/src/core/switchboard_engine.c"
        "${UHURA_ROOT}/src/core/switchboard_client.c"
        "${UHURA_ROOT}/src/core/wire_proto.c"
        "${UHURA_ROOT}/src/core/wire_crypto.c"
        "${UHURA_ROOT}/src/core/node_config.c"
        "${UHURA_ROOT}/src/core/panel_map.c"
        "${UHURA_ROOT}/src/core/panel_input.c"
        "${UHURA_ROOT}/src/core/panel_leds.c"
        "${UHURA_ROOT}/src/core/talk_arbiter.c"
        "${UHURA_ROOT}/src/core/audio_dsp.c"
        "${UHURA_ROOT}/src/core/spsc_pcm_ring.c"
        "${UHURA_ROOT}/src/core/opus_codec.c"
        "${UHURA_ROOT}/src/core/jitter_buffer.c"
        "${UHURA_ROOT}/src/core/duplex_gate.c"
        "${UHURA_ROOT}/src/core/tone_synth.c"
        "${UHURA_ROOT}/src/core/pcm_meter.c"
        "${UHURA_ROOT}/src/core/loopback_recorder.c"
        "${UHURA_ROOT}/src/core/discovery_engine.c"
        "${UHURA_ROOT}/src/core/intercom_core.c"
        "${UHURA_ROOT}/src/core/rx_talk_tracker.c"
    "${UHURA_ROOT}/src/core/message_inbox.c"
    "${UHURA_ROOT}/src/core/message_player.c"
    "${UHURA_ROOT}/src/core/panel_gesture.c"
    "${UHURA_ROOT}/src/core/message_service.c"
        "${UHURA_ROOT}/src/core/message_inbox.c"
        "${UHURA_ROOT}/src/core/message_player.c"
        "${UHURA_ROOT}/src/core/panel_gesture.c"
        "${UHURA_ROOT}/src/core/message_service.c"
    INCLUDE_DIRS
        "${UHURA_ROOT}/include"
    PRIV_INCLUDE_DIRS
        "${UHURA_ROOT}/src/core/crypto"
    REQUIRES
        libopus
)

# Enforce identical C23 + NASA Power of 10 strict flags on UHURA core sources!
set(UHURA_OWN_CORE_SRCS
    "${UHURA_ROOT}/src/core/types.c"
    "${UHURA_ROOT}/src/core/crypto_identity.c"
    "${UHURA_ROOT}/src/core/lan_beacon.c"
    "${UHURA_ROOT}/src/core/switchboard_proto.c"
    "${UHURA_ROOT}/src/core/switchboard_engine.c"
    "${UHURA_ROOT}/src/core/switchboard_client.c"
    "${UHURA_ROOT}/src/core/wire_proto.c"
    "${UHURA_ROOT}/src/core/wire_crypto.c"
    "${UHURA_ROOT}/src/core/audio_dsp.c"
    "${UHURA_ROOT}/src/core/spsc_pcm_ring.c"
    "${UHURA_ROOT}/src/core/opus_codec.c"
    "${UHURA_ROOT}/src/core/jitter_buffer.c"
    "${UHURA_ROOT}/src/core/duplex_gate.c"
    "${UHURA_ROOT}/src/core/tone_synth.c"
    "${UHURA_ROOT}/src/core/intercom_core.c"
    "${UHURA_ROOT}/src/core/rx_talk_tracker.c"
    "${UHURA_ROOT}/src/core/panel_map.c"
    "${UHURA_ROOT}/src/core/panel_input.c"
    "${UHURA_ROOT}/src/core/panel_leds.c"
    "${UHURA_ROOT}/src/core/talk_arbiter.c"
)

set_source_files_properties(${UHURA_OWN_CORE_SRCS} PROPERTIES
    COMPILE_OPTIONS "-std=c23;-Wall;-Wextra;-Werror;-Wconversion;-Wsign-conversion;-Wshadow;-Wstrict-prototypes;-Wmissing-prototypes;-Wvla;-fno-common"
)
