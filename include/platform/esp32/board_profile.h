#ifndef UHURA_PLATFORM_ESP32_BOARD_PROFILE_H
#define UHURA_PLATFORM_ESP32_BOARD_PROFILE_H

#include "core/duplex_gate.h"
#include "core/panel_leds.h"
#include "core/panel_map.h"
#include "core/types.h"

/* =========================================================================
 * Multi-Board ESP32 Hardware Abstraction Types (Rule 2, Rule 3 & Rule 7)
 *
 * Isolates physical pinouts, amplifier kinds, power-sense dividers, and
 * strapping-pin constraints inside declarative per-board profiles so core
 * and ESP32 drivers stay free of #ifdef spaghetti when switching boards.
 * ========================================================================= */

typedef struct { uint8_t  pin;   } GpioPin;              /* Mandatory GPIO pin */
typedef struct { int16_t  pin;   } OptGpioPin;           /* -1 = absent on board */
typedef struct { uint8_t  addr7; } I2cAddr7;             /* 7-bit I2C address (0x08..0x77) */
typedef struct { uint32_t hz;    } I2cClockHz;           /* I2C bus clock in Hz */
typedef struct { uint32_t mv;    } Millivolts;           /* Measured rail voltage in mV */
typedef struct { uint16_t num; uint16_t den; } VoltageDividerScale; /* V_rail = V_adc * num / den */
typedef struct { uint64_t us;    } ElapsedTimeUs;        /* Measured benchmark duration */
typedef struct { uint32_t bytes; } MemoryBytes;          /* Free heap / stack watermark */
typedef struct { uint8_t  db;    } MicPreGainDb;         /* Digital mic pre-gain: 0/6/12/18/24 dB */

typedef enum {
    BOARD_ID_SONOCOTTA_LOUDER_ESP32_H9 = 1,
    BOARD_ID_UHURA_CUSTOM_PROTO        = 2
} BoardId;

typedef enum {
    AMP_KIND_NONE         = 0,
    AMP_KIND_TI_TAS5805M  = 1, /* I2C + I2S + PDN# + FAULT# (Louder-ESP32 H9) */
    AMP_KIND_GPIO_ENABLE  = 2  /* Simple pin-controlled I2S DAC e.g. MAX98357A / PCM5102A */
} AudioAmpKind;

typedef enum {
    MIC_SOURCE_SYNTH_TONE = 0, /* Deterministic 440 Hz test voice (unpopulated mic header) */
    MIC_SOURCE_I2S_LEFT   = 1, /* 24-bit I2S MEMS mic on Left slot (LR = GND) */
    MIC_SOURCE_I2S_RIGHT  = 2  /* 24-bit I2S MEMS mic on Right slot (LR = 3V3) */
} MicSourceMode;

typedef enum {
    BOARD_HAL_OK = 0,
    BOARD_HAL_ERR_INVALID_PIN,
    BOARD_HAL_ERR_PSRAM_CONFLICT,
    BOARD_HAL_ERR_GPIO_CONFIG,
    BOARD_HAL_ERR_ADC_INIT,
    BOARD_HAL_ERR_ADC_READ
} BoardHalError;

/* Declarative, immutable hardware profile for one ESP32 board variant */
typedef struct {
    BoardId             id;
    const char         *name;
    const char         *mcu_module;
    AudioAmpKind        amp_kind;
    I2cAddr7            expected_amp_addr;  /* Primary expected 7-bit I2C addr (0 if none) */

    /* Shared or split I2S audio bus */
    GpioPin             i2s_bclk;
    GpioPin             i2s_ws;
    GpioPin             i2s_dout;
    OptGpioPin          i2s_din;
    OptGpioPin          i2s_mclk;
    MicPreGainDb        mic_pre_gain;       /* 24-bit I2S MEMS -> PCM16 gain (6 dB steps) */

    /* Shared I2C control bus (TAS5805M, MCP23017, optional OLED) */
    OptGpioPin          i2c_sda;
    OptGpioPin          i2c_scl;
    I2cClockHz          i2c_clock;
    bool                i2c_enable_internal_pullups;

    /* Amplifier power-down / mute & fault supervision */
    OptGpioPin          amp_pdn_pin;        /* Active-HIGH enable (PDN# = LOW keeps amp silent) */
    OptGpioPin          amp_fault_pin;      /* Active-LOW open-drain fault input */
    bool                amp_fault_input_only_no_pullup;

    /* Supply voltage ADC sense (e.g. H9 1:10 VDD divider on GPIO36) */
    OptGpioPin          vdd_sense_adc_pin;
    VoltageDividerScale vdd_divider;        /* { .num = 10U, .den = 1U } for 180k/20k divider */
    Millivolts          usb_only_threshold; /* Below this VDD, cap volume to protect USB VBUS */
    VolumePercent       usb_safe_max_vol;   /* Safe volume ceiling when powered from USB-C */

    /* Onboard push button & auxiliary peripheral safe-park pins */
    OptGpioPin          onboard_ptt_pin;    /* Active-LOW button (e.g. SW4 GPIO0 on Louder-ESP32) */
    OptGpioPin          eth_spi_cs_pin;     /* Driven HIGH in idle so W5500 SPI stays quiet */
    OptGpioPin          eth_rst_pin;        /* Driven HIGH (deasserted) or defined idle state */
    bool                forbid_gpio16_17;   /* True on ESP32-WROVER-IE (internal 3.3V Quad PSRAM) */

    /* Step B5: optional button panel (MCP23017 on the shared I2C bus) */
    const PanelPinMap     *panel_map;           /* NULL = board has no button panel */
    I2cAddr7               panel_expander_addr; /* 0x20 with A0..A2 at GND */

    /* Step B5: optional WS2812B status-LED chain */
    OptGpioPin             led_strip_pin;       /* Data out (via 3.3 V -> 5 V level shifter) */
    const PanelLedLayout  *led_layout;          /* NULL = no LED chain */
    LedCurrentModel        led_current;         /* NOT in the WS2812B datasheet: measured value */
    CurrentUa              led_budget_usb;      /* Chain budget on USB power */
    CurrentUa              led_budget_dc;       /* Chain budget on barrel DC */
    LedBrightness          led_brightness;      /* Default global brightness */
} BoardDescriptor;

/* Owned state proving safe pin parking has been applied at boot */
typedef struct {
    BoardId active_board;
    bool    amp_held_in_reset;
    bool    is_initialized;
} BoardSafeBoot_Owned;

/* Inline Strong-Type helper */
NODISCARD static inline bool OptGpioPin_is_present(OptGpioPin opt) {
    return opt.pin >= 0;
}

/* Returns the active compile-time selected board profile */
NODISCARD const BoardDescriptor *BoardProfile_active(void);

/* Validates pin invariants (e.g. never touching GPIO16/17 on WROVER-IE) and
 * immediately parks amplifier PDN# LOW, W5500 CS HIGH, and button inputs safely. */
NODISCARD BoardHalError BoardSafeBoot_init(
    BoardSafeBoot_Owned   *ctx,
    const BoardDescriptor *board
);

/* Reads the instantaneous state of the onboard PTT button (SW4 / BOOT if present) */
NODISCARD PttButtonState BoardSafeBoot_read_onboard_ptt(
    const BoardSafeBoot_Owned *ctx,
    const BoardDescriptor     *board
);

#endif /* UHURA_PLATFORM_ESP32_BOARD_PROFILE_H */
