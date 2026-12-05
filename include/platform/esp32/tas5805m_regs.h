#ifndef UHURA_PLATFORM_ESP32_TAS5805M_REGS_H
#define UHURA_PLATFORM_ESP32_TAS5805M_REGS_H

#include "platform/esp32/i2c_bus_esp32.h"

/* =========================================================================
 * TI TAS5805M Register Map (Book 0 / Page 0) & Pure Decoders (AGENTS.md Rule 6)
 *
 * Header-only, zero ESP-IDF headers: every decision made from register bytes
 * (address choice, DIE_ID check, power-state decode) is unit-tested on the
 * Linux host (tests/test_tas5805m_regs.c) before it ever runs on hardware.
 * ========================================================================= */

typedef enum {
    TAS5805M_REG_PAGE_SELECT    = 0x00,
    TAS5805M_REG_RESET_CTRL     = 0x01,
    TAS5805M_REG_DEVICE_CTRL_1  = 0x02,
    TAS5805M_REG_DEVICE_CTRL_2  = 0x03,
    TAS5805M_REG_SAP_CTRL1      = 0x33,
    TAS5805M_REG_FS_MON         = 0x37,
    TAS5805M_REG_BCK_MON        = 0x38,
    TAS5805M_REG_CLKDET_STATUS  = 0x39,
    TAS5805M_REG_DIG_VOL_CTL    = 0x4C,
    TAS5805M_REG_DIE_ID         = 0x67,
    TAS5805M_REG_POWER_STATE    = 0x68,
    TAS5805M_REG_AUTOMUTE_STATE = 0x69,
    TAS5805M_REG_CHAN_FAULT     = 0x70,
    TAS5805M_REG_GLOBAL_FAULT1  = 0x71,
    TAS5805M_REG_GLOBAL_FAULT2  = 0x72,
    TAS5805M_REG_OT_WARNING     = 0x73,
    TAS5805M_REG_FAULT_CLEAR    = 0x78,
    TAS5805M_REG_BOOK_SELECT    = 0x7F
} Tas5805mReg;

enum {
    TAS5805M_ADDR_FIRST       = 0x2CU, /* ADR pin strap range: 0x2C..0x2F */
    TAS5805M_ADDR_LAST        = 0x2FU,
    /* DIE_ID (0x67): TAS5805M/TAS5806M family reset value is 0x00 (TAS5806MD datasheet,
     * confirmed on Louder-ESP32 H9 silicon 2026-12-05). 0x95 belongs to TAS5825M! */
    TAS5805M_DIE_ID_EXPECTED  = 0x00U,
    TAS5805M_POWER_STATE_MASK = 0x03U,
    /* Reset-default fingerprint (read before any write), measured on H9 silicon */
    TAS5805M_RESET_DEVICE_CTRL_2 = 0x10U, /* DIS_DSP=1, DEEP SLEEP */
    TAS5805M_RESET_SAP_CTRL1     = 0x02U, /* I2S, 24-bit word length */
    TAS5805M_RESET_DIG_VOL       = 0x30U, /* 0 dB */
    TAS5805M_PDN_PROBE_DIG_VOL   = 0x31U  /* -0.5 dB: harmless marker for the PDN# reset proof */
};

typedef enum {
    TAS5805M_POWER_DEEP_SLEEP = 0,
    TAS5805M_POWER_SLEEP      = 1,
    TAS5805M_POWER_HI_Z       = 2,
    TAS5805M_POWER_PLAY       = 3
} Tas5805mPowerState;

/* Raw register snapshot (Book 0 / Page 0) for diagnostics and fault supervision */
typedef struct {
    I2cRegVal device_ctrl_2;
    I2cRegVal sap_ctrl1;
    I2cRegVal fs_mon;
    I2cRegVal bck_mon;
    I2cRegVal clkdet_status;
    I2cRegVal dig_vol;
    I2cRegVal die_id;
    I2cRegVal power_state;
    I2cRegVal automute_state;
    I2cRegVal chan_fault;
    I2cRegVal global_fault1;
    I2cRegVal global_fault2;
    I2cRegVal ot_warning;
} Tas5805mRegSnapshot;

NODISCARD static inline I2cRegAddr Tas5805m_reg(Tas5805mReg reg) {
    return (I2cRegAddr){ .reg = (uint8_t)reg };
}

NODISCARD static inline bool Tas5805m_is_candidate_addr(I2cAddr7 addr) {
    return (addr.addr7 >= TAS5805M_ADDR_FIRST) && (addr.addr7 <= TAS5805M_ADDR_LAST);
}

NODISCARD static inline bool Tas5805m_is_expected_die_id(I2cRegVal die_id) {
    return die_id.val == TAS5805M_DIE_ID_EXPECTED;
}

NODISCARD static inline Tas5805mPowerState Tas5805m_decode_power_state(I2cRegVal raw) {
    return (Tas5805mPowerState)(raw.val & TAS5805M_POWER_STATE_MASK);
}

NODISCARD static inline const char *Tas5805m_power_state_name(Tas5805mPowerState st) {
    switch (st) {
        case TAS5805M_POWER_DEEP_SLEEP: return "DEEP SLEEP";
        case TAS5805M_POWER_SLEEP:      return "SLEEP";
        case TAS5805M_POWER_HI_Z:       return "HI-Z";
        case TAS5805M_POWER_PLAY:       return "PLAY";
        default:                        return "?";
    }
}

/* True if the snapshot still shows the untouched power-on register defaults.
 * Together with DIE_ID this identifies a freshly reset TAS5805M. */
NODISCARD static inline bool Tas5805m_snapshot_is_reset_default(const Tas5805mRegSnapshot *snap) {
    assert(snap != NULL);
    return (snap->device_ctrl_2.val == TAS5805M_RESET_DEVICE_CTRL_2) &&
           (snap->sap_ctrl1.val == TAS5805M_RESET_SAP_CTRL1) &&
           (snap->dig_vol.val == TAS5805M_RESET_DIG_VOL);
}

/* True if any chip-level fault bit is set (channel over-current/DC, clock,
 * PVDD over/under-voltage, over-temperature shutdown). */
NODISCARD static inline bool Tas5805m_snapshot_has_fault(const Tas5805mRegSnapshot *snap) {
    assert(snap != NULL);
    return (snap->chan_fault.val != 0U) ||
           (snap->global_fault1.val != 0U) ||
           (snap->global_fault2.val != 0U);
}

/*
 * Chooses the amplifier address from an I2C scan: the board's expected address
 * wins if it answered; otherwise the first answering address in 0x2C..0x2F.
 * Returns false if no candidate answered (amp absent, PDN# low, or bus fault).
 */
NODISCARD static inline bool Tas5805m_pick_addr(
    const I2cScanResult *scan,
    I2cAddr7             expected,
    I2cAddr7            *out_addr
) {
    assert(scan != NULL);
    assert(out_addr != NULL);
    assert(scan->count <= UHURA_I2C_SCAN_MAX_DEVICES);

    *out_addr = (I2cAddr7){0};
    bool have_fallback = false;
    I2cAddr7 fallback  = {0};

    for (uint8_t i = 0U; i < scan->count; ++i) {
        const I2cAddr7 a = scan->found[i];
        if (!Tas5805m_is_candidate_addr(a)) {
            continue;
        }
        if (a.addr7 == expected.addr7) {
            *out_addr = a;
            return true;
        }
        if (!have_fallback) {
            fallback      = a;
            have_fallback = true;
        }
    }
    if (have_fallback) {
        *out_addr = fallback;
    }
    return have_fallback;
}

#endif /* UHURA_PLATFORM_ESP32_TAS5805M_REGS_H */
