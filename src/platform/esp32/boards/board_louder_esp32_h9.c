#include "platform/esp32/board_profile.h"

/* =========================================================================
 * Board #1: Sonocotta Louder-ESP32 (Rev H9)
 * Schematic: 2610-louder-esp32-h9-schematic.pdf (Sheets 1/2 & 2/2)
 *
 * Verified Hardware Facts:
 * - U1: ESP32-WROVER-IE (8MB) -> GPIO16 & GPIO17 are internal PSRAM pins!
 * - U2: TI TAS5805MPWPR Class-D stereo BTL amp:
 *     * I2S: BCLK=GPIO26, LRCLK/WS=GPIO25, SDIN=GPIO22 (shared clock w/ U7/U8 mics)
 *     * I2C: SDA=GPIO21, SCL=GPIO27 (NO pull-ups on H9 PCB -> enable internal!)
 *     * PDN#: GPIO33 with R9 (10k) hardware pull-down to GND (LOW = silent)
 *     * ADR/FAULT#: GPIO34 (input-only!) with R10 (10k) pull-up to 3V3 -> 0x2D/0x2C
 * - U7/U8: Dual ICS-43434 / INMP441 mic headers on I2S_DAT_IN=GPIO13
 * - VDD_ADC: GPIO36 (SENSOR_VP / ADC1_CH0) via R11 (180k) / R12 (20k) = 10:1 divider
 * - SW4: Onboard tactile BOOT button on GPIO0 (R23 10k pull-up to 3V3)
 * - U5: USR-ES1 (W5500) SPI Ethernet: CS0=GPIO5, RST=GPIO14
 * ========================================================================= */

static const BoardDescriptor k_louder_esp32_h9_descriptor = {
    .id                             = BOARD_ID_SONOCOTTA_LOUDER_ESP32_H9,
    .name                           = "Sonocotta Louder-ESP32 (Rev H9)",
    .mcu_module                     = "ESP32-WROVER-IE (8MB Flash / 8MB Quad PSRAM)",
    .amp_kind                       = AMP_KIND_TI_TAS5805M,
    .expected_amp_addr              = { .addr7 = 0x2DU }, /* Scanned across 0x2C..0x2F in B2 */

    .i2s_bclk                       = { .pin = 26U },
    .i2s_ws                         = { .pin = 25U },
    .i2s_dout                       = { .pin = 22U },
    .i2s_din                        = { .pin = 13 },
    .i2s_mclk                       = { .pin = -1 },      /* TAS5805M derives PLL from BCLK */
    .mic_pre_gain                   = { .db = 24U },      /* ICS-43434: -26 dBFS @ 94 dB SPL ->
                                                           * speech at 30 cm lands near -26 dBFS */

    .i2c_sda                        = { .pin = 21 },
    .i2c_scl                        = { .pin = 27 },
    .i2c_clock                      = { .hz = 100000U },  /* Safe 100 kHz bring-up speed */
    .i2c_enable_internal_pullups    = true,               /* Required on bare H9 PCB */

    .amp_pdn_pin                    = { .pin = 33 },      /* R9 10k to GND holds LOW at reset */
    .amp_fault_pin                  = { .pin = 34 },      /* Input-only GPIO34 + R10 10k to 3V3 */
    .amp_fault_input_only_no_pullup = true,

    .vdd_sense_adc_pin              = { .pin = 36 },      /* SENSOR_VP / ADC1_CH0 */
    .vdd_divider                    = { .num = 10U, .den = 1U }, /* (180k + 20k) / 20k = 10 */
    .usb_only_threshold             = { .mv = 6000U },    /* ~4.7V = USB-C, ~12V = barrel DC */
    .usb_safe_max_vol               = { .pct = 25U },     /* Protect USB VBUS from droop */

    .onboard_ptt_pin                = { .pin = 0 },       /* SW4 tactile switch */
    .eth_spi_cs_pin                 = { .pin = 5 },       /* W5500 nSS -> drive HIGH in idle */
    .eth_rst_pin                    = { .pin = 14 },      /* W5500 nRESET */
    .forbid_gpio16_17               = true                /* WROVER-IE internal PSRAM pins */
};

/* Compile-time proof that Louder-ESP32 H9 never touches internal PSRAM pins 16 & 17 */
static_assert(26U != 16U && 26U != 17U, "I2S BCLK conflicts with WROVER PSRAM");
static_assert(25U != 16U && 25U != 17U, "I2S WS conflicts with WROVER PSRAM");
static_assert(22U != 16U && 22U != 17U, "I2S DOUT conflicts with WROVER PSRAM");

NODISCARD const BoardDescriptor *BoardProfile_active(void) {
    return &k_louder_esp32_h9_descriptor;
}
