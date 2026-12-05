#include "platform/esp32/board_profile.h"

/* =========================================================================
 * Board #2 (Template): Future Custom UHURA Intercom Board (e.g. ESP32-S3)
 *
 * Ready for when we transition from the Louder-ESP32 PoC board to a dedicated
 * intercom enclosure PCB (e.g. ESP32-S3-WROOM-1-N8R8 + simple pin-muted I2S
 * Class-D amp + ICS-43434 MEMS mic + MCP23017 physical person buttons/LEDs).
 * ========================================================================= */

static const BoardDescriptor k_uhura_custom_proto_descriptor = {
    .id                             = BOARD_ID_UHURA_CUSTOM_PROTO,
    .name                           = "UHURA Custom Intercom Prototype (ESP32-S3)",
    .mcu_module                     = "ESP32-S3-WROOM-1-N8R8 (8MB Flash / 8MB PSRAM)",
    .amp_kind                       = AMP_KIND_GPIO_ENABLE,
    .expected_amp_addr              = { .addr7 = 0U },

    .i2s_bclk                       = { .pin = 5U },
    .i2s_ws                         = { .pin = 6U },
    .i2s_dout                       = { .pin = 7U },
    .i2s_din                        = { .pin = 4 },
    .i2s_mclk                       = { .pin = -1 },
    .mic_pre_gain                   = { .db = 24U },      /* ICS-43434 default, retune on board */

    .i2c_sda                        = { .pin = 8 },
    .i2c_scl                        = { .pin = 9 },
    .i2c_clock                      = { .hz = 400000U },
    .i2c_enable_internal_pullups    = false,              /* Dedicated 4.7k pull-ups on PCB */

    .amp_pdn_pin                    = { .pin = 15 },      /* SD_MODE / Enable pin */
    .amp_fault_pin                  = { .pin = -1 },
    .amp_fault_input_only_no_pullup = false,

    .vdd_sense_adc_pin              = { .pin = -1 },
    .vdd_divider                    = { .num = 1U, .den = 1U },
    .usb_only_threshold             = { .mv = 0U },
    .usb_safe_max_vol               = { .pct = 100U },

    .onboard_ptt_pin                = { .pin = 0 },
    .eth_spi_cs_pin                 = { .pin = -1 },
    .eth_rst_pin                    = { .pin = -1 },
    .forbid_gpio16_17               = false,

    .panel_map                      = NULL,               /* Define when the PCB exists */
    .panel_expander_addr            = { .addr7 = 0x20U },
    .led_strip_pin                  = { .pin = -1 },
    .led_layout                     = NULL,
    .led_current                    = { .per_channel_full = { .ua = 0U }, .quiescent_per_led = { .ua = 0U } },
    .led_budget_usb                 = { .ua = 0U },
    .led_budget_dc                  = { .ua = 0U },
    .led_brightness                 = { .level = 0U }
};

NODISCARD const BoardDescriptor *BoardProfile_active(void) {
    return &k_uhura_custom_proto_descriptor;
}
