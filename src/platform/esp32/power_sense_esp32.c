#include "platform/esp32/power_sense_esp32.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

#include <string.h>

enum {
    POWER_SENSE_OVERSAMPLE_COUNT = 8U,
    POWER_SENSE_UVLO_MV          = 4400U /* TAS5805M min PVDD is 4.5 V */
};

NODISCARD BoardHalError PowerSense_init(
    PowerSense_Owned      *ctx,
    const BoardDescriptor *board
) {
    assert(ctx != NULL);
    assert(board != NULL);
    memset(ctx, 0, sizeof(*ctx));

    if (!OptGpioPin_is_present(board->vdd_sense_adc_pin)) {
        ctx->has_sensor     = false;
        ctx->is_initialized = true;
        return BOARD_HAL_OK;
    }

    adc_unit_t    unit_id = ADC_UNIT_1;
    adc_channel_t channel = ADC_CHANNEL_0;
    if (adc_oneshot_io_to_channel((int)board->vdd_sense_adc_pin.pin, &unit_id, &channel) != ESP_OK) {
        return BOARD_HAL_ERR_ADC_INIT;
    }

    /* Only ADC_UNIT_1 is safe alongside Wi-Fi on ESP32 (ADC2 shares arbiter with Wi-Fi!) */
    if (unit_id != ADC_UNIT_1) {
        return BOARD_HAL_ERR_ADC_INIT;
    }

    adc_oneshot_unit_handle_t unit_handle = NULL;
    const adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id  = unit_id,
        .clk_src  = ADC_RTC_CLK_SRC_DEFAULT,
        .ulp_mode = ADC_ULP_MODE_DISABLE
    };
    if (adc_oneshot_new_unit(&init_cfg, &unit_handle) != ESP_OK) {
        return BOARD_HAL_ERR_ADC_INIT;
    }

    const adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_DB_12, /* Required by Louder-ESP32 H9 PR #207 (up to ~3.1V = 31V VDD) */
        .bitwidth = ADC_BITWIDTH_DEFAULT
    };
    if (adc_oneshot_config_channel(unit_handle, channel, &chan_cfg) != ESP_OK) {
        (void)adc_oneshot_del_unit(unit_handle);
        return BOARD_HAL_ERR_ADC_INIT;
    }

    adc_cali_handle_t cali_handle = NULL;
    bool calibrated = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = unit_id,
        .chan     = channel,
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali_handle) == ESP_OK) {
        calibrated = true;
    }
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    const adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id      = unit_id,
        .atten        = ADC_ATTEN_DB_12,
        .bitwidth     = ADC_BITWIDTH_DEFAULT,
#if CONFIG_IDF_TARGET_ESP32
        .default_vref = 1100U
#endif
    };
    if (adc_cali_create_scheme_line_fitting(&cali_cfg, &cali_handle) == ESP_OK) {
        calibrated = true;
    }
#endif

    ctx->adc_unit_handle = (void *)unit_handle;
    ctx->adc_cali_handle = (void *)cali_handle;
    ctx->adc_channel     = (int)channel;
    ctx->divider         = board->vdd_divider;
    ctx->usb_threshold   = board->usb_only_threshold;
    ctx->usb_max_vol     = board->usb_safe_max_vol;
    ctx->has_sensor      = true;
    ctx->has_calibration = calibrated;
    ctx->is_initialized  = true;
    return BOARD_HAL_OK;
}

NODISCARD BoardHalError PowerSense_read(
    const PowerSense_Owned *ctx,
    PowerSenseReading      *out_reading
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(out_reading != NULL);

    *out_reading = (PowerSenseReading){
        .vdd_mv                 = { .mv = 0U },
        .adc_pin_mv             = { .mv = 0U },
        .source_kind            = POWER_SOURCE_UNKNOWN,
        .recommended_max_volume = { .pct = 100U }
    };

    if (!ctx->has_sensor) {
        return BOARD_HAL_OK;
    }

    adc_oneshot_unit_handle_t unit_handle = (adc_oneshot_unit_handle_t)ctx->adc_unit_handle;
    const adc_channel_t       channel     = (adc_channel_t)ctx->adc_channel;

    /* Bounded 8-sample average for clean ripple rejection (NASA Power of 10 bounded loop) */
    int32_t raw_sum = 0;
    for (uint32_t i = 0U; i < POWER_SENSE_OVERSAMPLE_COUNT; ++i) {
        int raw_sample = 0;
        if (adc_oneshot_read(unit_handle, channel, &raw_sample) != ESP_OK) {
            return BOARD_HAL_ERR_ADC_READ;
        }
        raw_sum += (int32_t)raw_sample;
    }

    const int raw_avg = (int)(raw_sum / (int32_t)POWER_SENSE_OVERSAMPLE_COUNT);
    int pin_mv_int = 0;

    if (ctx->has_calibration && (ctx->adc_cali_handle != NULL)) {
        adc_cali_handle_t cali_handle = (adc_cali_handle_t)ctx->adc_cali_handle;
        if (adc_cali_raw_to_voltage(cali_handle, raw_avg, &pin_mv_int) != ESP_OK) {
            return BOARD_HAL_ERR_ADC_READ;
        }
    } else {
        /* Fallback linear conversion for 12-bit 12 dB (~3100 mV full scale) */
        pin_mv_int = (raw_avg * 3100) / 4095;
    }

    if (pin_mv_int < 0) {
        pin_mv_int = 0;
    }

    const uint32_t pin_mv = (uint32_t)pin_mv_int;
    const uint32_t den    = (ctx->divider.den > 0U) ? (uint32_t)ctx->divider.den : 1U;
    const uint32_t vdd_mv = (pin_mv * (uint32_t)ctx->divider.num) / den;

    PowerSupplyKind kind    = POWER_SOURCE_EXTERNAL_DC;
    VolumePercent   max_vol = { .pct = 100U };

    if (vdd_mv < POWER_SENSE_UVLO_MV) {
        kind    = POWER_SOURCE_UNDER_UVLO;
        max_vol = (VolumePercent){ .pct = 0U };
    } else if (vdd_mv < ctx->usb_threshold.mv) {
        kind    = POWER_SOURCE_USB_LIMITED;
        max_vol = ctx->usb_max_vol;
    }

    *out_reading = (PowerSenseReading){
        .vdd_mv                 = { .mv = vdd_mv },
        .adc_pin_mv             = { .mv = pin_mv },
        .source_kind            = kind,
        .recommended_max_volume = max_vol
    };
    return BOARD_HAL_OK;
}
