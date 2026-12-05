#ifndef UHURA_PLATFORM_ESP32_AMP_TAS5805M_H
#define UHURA_PLATFORM_ESP32_AMP_TAS5805M_H

#include "platform/esp32/i2c_bus_esp32.h"
#include "platform/esp32/tas5805m_regs.h"

/* =========================================================================
 * TI TAS5805M Class-D Amplifier Driver (Louder-ESP32 H9)
 * Datasheet: docs/datasheets/ti_tas5805m_datasheet_slaseh5d.pdf (SLASEH5D)
 *
 * Step B2a: hardware power-down (PDN# LOW) -> silent DEEP SLEEP + readback.
 * Step B2b: datasheet §7.5.3.1 start-up: Hi-Z with DSP on -> >= 5 ms ->
 *           FAULTZ pin + volume (supply ceiling) -> FAULT_CLEAR -> PLAY.
 *           No RESET_CTRL: the preceding PDN# pulse already reset the chip,
 *           and RST_MOD would also clear the DSP coefficient RAM.
 * Shutdown follows §7.5.3.2: Hi-Z -> >= 6 ms -> PDN# LOW.
 *
 * Required call order (enforced by asserts):
 *   AudioI2s_start()                   -> BCLK/LRCLK running with zeros
 *   Tas5805mAmp_init()                 -> PDN# still LOW
 *   Tas5805mAmp_release_power_down()   -> PDN# HIGH, waits >= 15 ms
 *   Tas5805mAmp_attach()               -> I2C device, Book 0/Page 0, DIE_ID read
 *   Tas5805mAmp_read_snapshot()        -> any time after attach
 *   Tas5805mAmp_start_play()           -> Hi-Z -> volume -> PLAY (Step B2b)
 * On any I2C failure the caller invokes Tas5805mAmp_shutdown().
 * ========================================================================= */

enum {
    TAS5805M_PDN_SETTLE_MS = 15U, /* Datasheet t >= 5 ms after PDN# rise; 3x margin */
    TAS5805M_I2C_TIMEOUT_MS = 20U,
    TAS5805M_HIZ_SETTLE_MS  = 5U,  /* §7.5.3.1 step 5: >= 5 ms after Hi-Z + DSP enable */
    TAS5805M_PLAY_SETTLE_MS = 10U, /* Time before POWER_STATE is verified */
    TAS5805M_SHUTDOWN_MS    = 6U   /* §7.5.3.2: >= 6 ms in Hi-Z before PDN# LOW */
};

typedef enum {
    AMP_OK = 0,
    AMP_ERR_NOT_PRESENT,       /* Board has no TAS5805M / PDN# pin */
    AMP_ERR_GPIO,
    AMP_ERR_I2C_ATTACH,
    AMP_ERR_I2C_IO,
    AMP_ERR_NOT_POWERED,
    AMP_ERR_STATE              /* Chip did not reach the requested power state */
} AmpError;

typedef struct {
    I2cBus_Owned *bus;
    I2cAddr7      addr;
} Tas5805mAttachParams;

typedef enum {
    AMP_UNMUTED = 0,
    AMP_MUTED   = 1  /* DEVICE_CTRL_2 MUTE bit: chip ramps the volume down/up (no click) */
} AmpMuteState;

typedef struct {
    I2cDevice_Owned dev;
    GpioPin         pdn_pin;
    OptGpioPin      fault_pin;
    I2cRegVal       die_id;
    VolumePercent   volume;      /* Effective (already clamped) volume */
    VolumePercent   ceiling;     /* Supply-dependent maximum (USB-C: 25 %) */
    AmpMuteState    mute;
    bool            is_playing;
    bool            is_powered;  /* PDN# driven HIGH */
    bool            is_attached; /* I2C device registered and answered */
    bool            is_initialized;
} Tas5805mAmp_Owned;

/* Records pins only; PDN# stays LOW (BoardSafeBoot already parked it LOW). */
NODISCARD AmpError Tas5805mAmp_init(Tas5805mAmp_Owned *ctx, const BoardDescriptor *board);

/* Drives PDN# HIGH and waits TAS5805M_PDN_SETTLE_MS. Amp enters DEEP SLEEP (silent).
 * Precondition: I2S clocks are already running. */
NODISCARD AmpError Tas5805mAmp_release_power_down(Tas5805mAmp_Owned *ctx);

/* Registers the I2C device, selects Book 0 / Page 0 and reads DIE_ID. */
NODISCARD AmpError Tas5805mAmp_attach(Tas5805mAmp_Owned *ctx, Tas5805mAttachParams params);

NODISCARD AmpError Tas5805mAmp_read_snapshot(Tas5805mAmp_Owned *ctx, Tas5805mRegSnapshot *out);

/* Raw single-register access (diagnostics / bring-up proofs). Requires attach. */
NODISCARD AmpError Tas5805mAmp_read_reg(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal *out);
NODISCARD AmpError Tas5805mAmp_write_reg(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal val);

/* Step B2b: Hi-Z (DSP on) -> wait -> FAULTZ pin -> volume -> FAULT_CLEAR -> PLAY,
 * then verifies POWER_STATE == PLAY. Precondition: I2S clocks running, attached. */
NODISCARD AmpError Tas5805mAmp_start_play(Tas5805mAmp_Owned *ctx, Tas5805mVolumeRequest volume);

/* Changes the volume while playing (clamped to the ceiling). The chip ramps
 * DIG_VOL in 0.5 dB steps per sample (DIG_VOL_CTRL2 default), so no zipper/click. */
NODISCARD AmpError Tas5805mAmp_set_volume(Tas5805mAmp_Owned *ctx, Tas5805mVolumeRequest volume);

/* Soft mute / unmute while playing via DEVICE_CTRL_2 bit 3 (PLAY state kept). */
NODISCARD AmpError Tas5805mAmp_set_mute(Tas5805mAmp_Owned *ctx, AmpMuteState mute);

/* Graceful, pop-minimised stop: Hi-Z (best effort over I2C) -> 6 ms -> PDN# LOW.
 * Also safe when I2C is broken (A2.4): PDN# always goes LOW. Never reboots. */
void Tas5805mAmp_shutdown(Tas5805mAmp_Owned *ctx);

/* Immediate fallback: PDN# LOW without touching I2C. Never fails, never reboots. */
void Tas5805mAmp_force_power_down(Tas5805mAmp_Owned *ctx);

/* AMP_FAULT# line (active-LOW). Returns false if the board has no fault pin. */
NODISCARD bool Tas5805mAmp_fault_pin_asserted(const Tas5805mAmp_Owned *ctx);

#endif /* UHURA_PLATFORM_ESP32_AMP_TAS5805M_H */
