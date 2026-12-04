#include "platform/esp32/board_profile.h"

#include "driver/gpio.h"

#include <string.h>

NODISCARD static bool pin_conflicts_wrover_psram(int16_t pin) {
    return (pin == 16) || (pin == 17);
}

NODISCARD static BoardHalError check_board_psram_safety(const BoardDescriptor *board) {
    assert(board != NULL);
    if (!board->forbid_gpio16_17) {
        return BOARD_HAL_OK;
    }

    if (pin_conflicts_wrover_psram((int16_t)board->i2s_bclk.pin) ||
        pin_conflicts_wrover_psram((int16_t)board->i2s_ws.pin) ||
        pin_conflicts_wrover_psram((int16_t)board->i2s_dout.pin) ||
        pin_conflicts_wrover_psram(board->i2s_din.pin) ||
        pin_conflicts_wrover_psram(board->i2s_mclk.pin) ||
        pin_conflicts_wrover_psram(board->i2c_sda.pin) ||
        pin_conflicts_wrover_psram(board->i2c_scl.pin) ||
        pin_conflicts_wrover_psram(board->amp_pdn_pin.pin) ||
        pin_conflicts_wrover_psram(board->amp_fault_pin.pin) ||
        pin_conflicts_wrover_psram(board->vdd_sense_adc_pin.pin) ||
        pin_conflicts_wrover_psram(board->onboard_ptt_pin.pin) ||
        pin_conflicts_wrover_psram(board->eth_spi_cs_pin.pin) ||
        pin_conflicts_wrover_psram(board->eth_rst_pin.pin)) {
        return BOARD_HAL_ERR_PSRAM_CONFLICT;
    }
    return BOARD_HAL_OK;
}

NODISCARD static BoardHalError configure_output_level(OptGpioPin opt_pin, uint32_t level) {
    if (!OptGpioPin_is_present(opt_pin)) {
        return BOARD_HAL_OK;
    }

    const gpio_num_t g = (gpio_num_t)opt_pin.pin;
    /* Pre-load output latch BEFORE enabling output driver so zero glitch appears on pin! */
    if (gpio_set_level(g, level) != ESP_OK) {
        return BOARD_HAL_ERR_GPIO_CONFIG;
    }

    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << (uint32_t)opt_pin.pin),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE
    };
    if (gpio_config(&cfg) != ESP_OK) {
        return BOARD_HAL_ERR_GPIO_CONFIG;
    }
    if (gpio_set_level(g, level) != ESP_OK) {
        return BOARD_HAL_ERR_GPIO_CONFIG;
    }
    return BOARD_HAL_OK;
}

NODISCARD BoardHalError BoardSafeBoot_init(
    BoardSafeBoot_Owned   *ctx,
    const BoardDescriptor *board
) {
    assert(ctx != NULL);
    assert(board != NULL);
    memset(ctx, 0, sizeof(*ctx));

    const BoardHalError safety_err = check_board_psram_safety(board);
    if (safety_err != BOARD_HAL_OK) {
        return safety_err;
    }

    /* 1. Immediately hold audio amplifier in Power-Down / Mute (PDN# = LOW) */
    const BoardHalError pdn_err = configure_output_level(board->amp_pdn_pin, 0U);
    if (pdn_err != BOARD_HAL_OK) {
        return pdn_err;
    }

    /* 2. Park onboard W5500 Ethernet SPI CS HIGH & Reset HIGH so SPI bus stays quiet */
    const BoardHalError cs_err = configure_output_level(board->eth_spi_cs_pin, 1U);
    if (cs_err != BOARD_HAL_OK) {
        return cs_err;
    }
    const BoardHalError rst_err = configure_output_level(board->eth_rst_pin, 1U);
    if (rst_err != BOARD_HAL_OK) {
        return rst_err;
    }

    /* 3. Configure AMP_FAULT# input (on Louder-ESP32 GPIO34 is input-only w/ external R10 10k) */
    if (OptGpioPin_is_present(board->amp_fault_pin)) {
        const gpio_config_t fault_cfg = {
            .pin_bit_mask = (1ULL << (uint32_t)board->amp_fault_pin.pin),
            .mode         = GPIO_MODE_INPUT,
            .pull_up_en   = board->amp_fault_input_only_no_pullup
                                ? GPIO_PULLUP_DISABLE
                                : GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE
        };
        if (gpio_config(&fault_cfg) != ESP_OK) {
            return BOARD_HAL_ERR_GPIO_CONFIG;
        }
    }

    /* 4. Configure onboard PTT tactile button (SW4 / GPIO0 active-LOW) */
    if (OptGpioPin_is_present(board->onboard_ptt_pin)) {
        const bool is_input_only = (board->onboard_ptt_pin.pin >= 34);
        const gpio_config_t btn_cfg = {
            .pin_bit_mask = (1ULL << (uint32_t)board->onboard_ptt_pin.pin),
            .mode         = GPIO_MODE_INPUT,
            .pull_up_en   = is_input_only ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE
        };
        if (gpio_config(&btn_cfg) != ESP_OK) {
            return BOARD_HAL_ERR_GPIO_CONFIG;
        }
    }

    ctx->active_board      = board->id;
    ctx->amp_held_in_reset = OptGpioPin_is_present(board->amp_pdn_pin);
    ctx->is_initialized    = true;
    return BOARD_HAL_OK;
}

NODISCARD PttButtonState BoardSafeBoot_read_onboard_ptt(
    const BoardSafeBoot_Owned *ctx,
    const BoardDescriptor     *board
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(board != NULL);

    if (!OptGpioPin_is_present(board->onboard_ptt_pin)) {
        return PTT_RELEASED;
    }

    const int level = gpio_get_level((gpio_num_t)board->onboard_ptt_pin.pin);
    return (level == 0) ? PTT_PRESSED : PTT_RELEASED;
}
