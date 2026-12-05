#ifndef UHURA_PLATFORM_ESP32_AMP_TAS5805M_H
#define UHURA_PLATFORM_ESP32_AMP_TAS5805M_H

#include "platform/esp32/i2c_bus_esp32.h"
#include "platform/esp32/tas5805m_regs.h"

/* =========================================================================
 * TI TAS5805M Class-D Amplifier Driver (Louder-ESP32 H9) — Step B2a subset
 *
 * Step B2a only brings the amp from hardware power-down (PDN# LOW) into its
 * silent DEEP SLEEP state and reads it back over I2C. The output stage never
 * switches in B2a. Hi-Z -> volume -> Play follows in Step B2b.
 *
 * Required call order (enforced by asserts):
 *   AudioI2s_start()                   -> BCLK/LRCLK running with zeros
 *   Tas5805mAmp_init()                 -> PDN# still LOW
 *   Tas5805mAmp_release_power_down()   -> PDN# HIGH, waits >= 15 ms
 *   Tas5805mAmp_attach()               -> I2C device, Book 0/Page 0, DIE_ID read
 *   Tas5805mAmp_read_snapshot()        -> any time after attach
 * On any I2C failure the caller invokes Tas5805mAmp_force_power_down().
 * ========================================================================= */

enum {
    TAS5805M_PDN_SETTLE_MS = 15U, /* Datasheet t >= 5 ms after PDN# rise; 3x margin */
    TAS5805M_I2C_TIMEOUT_MS = 20U
};

typedef enum {
    AMP_OK = 0,
    AMP_ERR_NOT_PRESENT,       /* Board has no TAS5805M / PDN# pin */
    AMP_ERR_GPIO,
    AMP_ERR_I2C_ATTACH,
    AMP_ERR_I2C_IO,
    AMP_ERR_NOT_POWERED
} AmpError;

typedef struct {
    I2cBus_Owned *bus;
    I2cAddr7      addr;
} Tas5805mAttachParams;

typedef struct {
    I2cDevice_Owned dev;
    GpioPin         pdn_pin;
    OptGpioPin      fault_pin;
    I2cRegVal       die_id;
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

/* Safe fallback (A2.4): PDN# LOW immediately. Never fails, never reboots. */
void Tas5805mAmp_force_power_down(Tas5805mAmp_Owned *ctx);

/* AMP_FAULT# line (active-LOW). Returns false if the board has no fault pin. */
NODISCARD bool Tas5805mAmp_fault_pin_asserted(const Tas5805mAmp_Owned *ctx);

#endif /* UHURA_PLATFORM_ESP32_AMP_TAS5805M_H */
