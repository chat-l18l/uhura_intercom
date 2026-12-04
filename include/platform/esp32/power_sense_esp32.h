#ifndef UHURA_PLATFORM_ESP32_POWER_SENSE_H
#define UHURA_PLATFORM_ESP32_POWER_SENSE_H

#include "platform/esp32/board_profile.h"

/* =========================================================================
 * Supply Voltage (PVDD / VDD) Sense & USB-C Volume Guard (Rule 2, 3 & 7)
 *
 * On Sonocotta Louder-ESP32 Rev H9, R11 (180k) & R12 (20k) divide PVDD 10:1
 * onto GPIO36 (ADC1_CH0). Measuring PVDD distinguishes USB-C bench power
 * (~4.7 V behind Schottky D4) from external 12 V DC barrel power (~12.0 V).
 * ========================================================================= */

typedef enum {
    POWER_SOURCE_UNKNOWN     = 0, /* Board has no VDD sense divider */
    POWER_SOURCE_UNDER_UVLO  = 1, /* < 4400 mV: below TAS5805M 4.5 V minimum */
    POWER_SOURCE_USB_LIMITED = 2, /* ~4.4..6.0 V: running on USB-C VBUS -> cap volume! */
    POWER_SOURCE_EXTERNAL_DC = 3  /* >= 6.0 V: external 12V–24V adapter present */
} PowerSupplyKind;

typedef struct {
    Millivolts      vdd_mv;
    Millivolts      adc_pin_mv;
    PowerSupplyKind source_kind;
    VolumePercent   recommended_max_volume;
} PowerSenseReading;

typedef struct {
    void               *adc_unit_handle; /* Opaque adc_oneshot_unit_handle_t */
    void               *adc_cali_handle; /* Opaque adc_cali_handle_t (optional) */
    int                 adc_channel;
    VoltageDividerScale divider;
    Millivolts          usb_threshold;
    VolumePercent       usb_max_vol;
    bool                has_sensor;
    bool                has_calibration;
    bool                is_initialized;
} PowerSense_Owned;

NODISCARD BoardHalError PowerSense_init(
    PowerSense_Owned      *ctx,
    const BoardDescriptor *board
);

NODISCARD BoardHalError PowerSense_read(
    const PowerSense_Owned *ctx,
    PowerSenseReading      *out_reading
);

#endif /* UHURA_PLATFORM_ESP32_POWER_SENSE_H */
