#include "platform/esp32/amp_tas5805m.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

NODISCARD static DurationMs amp_i2c_timeout(void) {
    return (DurationMs){ .ms = TAS5805M_I2C_TIMEOUT_MS };
}

NODISCARD static AmpError amp_read(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal *out) {
    const I2cBusError err =
        I2cDevice_read_reg8(&ctx->dev, Tas5805m_reg(reg), amp_i2c_timeout(), out);
    return (err == I2C_BUS_OK) ? AMP_OK : AMP_ERR_I2C_IO;
}

NODISCARD static AmpError amp_write(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal val) {
    const I2cBusError err =
        I2cDevice_write_reg8(&ctx->dev, Tas5805m_reg(reg), val, amp_i2c_timeout());
    return (err == I2C_BUS_OK) ? AMP_OK : AMP_ERR_I2C_IO;
}

NODISCARD AmpError Tas5805mAmp_init(Tas5805mAmp_Owned *ctx, const BoardDescriptor *board) {
    assert(ctx != NULL);
    assert(board != NULL);

    *ctx = (Tas5805mAmp_Owned){0};

    if (board->amp_kind != AMP_KIND_TI_TAS5805M || !OptGpioPin_is_present(board->amp_pdn_pin)) {
        return AMP_ERR_NOT_PRESENT;
    }

    ctx->pdn_pin        = (GpioPin){ .pin = (uint8_t)board->amp_pdn_pin.pin };
    ctx->fault_pin      = board->amp_fault_pin;
    ctx->is_powered     = false;
    ctx->is_attached    = false;
    ctx->is_initialized = true;
    return AMP_OK;
}

NODISCARD AmpError Tas5805mAmp_release_power_down(Tas5805mAmp_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(!ctx->is_powered);

    if (gpio_set_level((gpio_num_t)ctx->pdn_pin.pin, 1U) != ESP_OK) {
        return AMP_ERR_GPIO;
    }
    ctx->is_powered = true;
    vTaskDelay(pdMS_TO_TICKS(TAS5805M_PDN_SETTLE_MS));
    return AMP_OK;
}

NODISCARD AmpError Tas5805mAmp_attach(Tas5805mAmp_Owned *ctx, Tas5805mAttachParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(params.bus != NULL);
    assert(Tas5805m_is_candidate_addr(params.addr));

    if (!ctx->is_powered) {
        return AMP_ERR_NOT_POWERED;
    }
    /* The IDF device handle is created once and kept across power-down cycles */
    if (!ctx->dev.is_attached &&
        I2cBus_add_device(params.bus, &ctx->dev, params.addr) != I2C_BUS_OK) {
        return AMP_ERR_I2C_ATTACH;
    }
    assert(ctx->dev.addr.addr7 == params.addr.addr7);

    /* Deterministic register window: Page 0 -> Book 0 -> Page 0 (datasheet order) */
    const I2cRegVal zero = { .val = 0x00U };
    AmpError err = amp_write(ctx, TAS5805M_REG_PAGE_SELECT, zero);
    if (err == AMP_OK) {
        err = amp_write(ctx, TAS5805M_REG_BOOK_SELECT, zero);
    }
    if (err == AMP_OK) {
        err = amp_write(ctx, TAS5805M_REG_PAGE_SELECT, zero);
    }
    if (err == AMP_OK) {
        err = amp_read(ctx, TAS5805M_REG_DIE_ID, &ctx->die_id);
    }
    if (err != AMP_OK) {
        return err;
    }

    ctx->is_attached = true;
    return AMP_OK;
}

NODISCARD AmpError Tas5805mAmp_read_snapshot(Tas5805mAmp_Owned *ctx, Tas5805mRegSnapshot *out) {
    assert(ctx != NULL);
    assert(out != NULL);

    *out = (Tas5805mRegSnapshot){0};
    if (!ctx->is_powered || !ctx->is_attached) {
        return AMP_ERR_NOT_POWERED;
    }

    typedef struct {
        Tas5805mReg reg;
        I2cRegVal  *dst;
    } RegRead;

    const RegRead reads[] = {
        { TAS5805M_REG_DEVICE_CTRL_2,  &out->device_ctrl_2 },
        { TAS5805M_REG_SAP_CTRL1,      &out->sap_ctrl1 },
        { TAS5805M_REG_FS_MON,         &out->fs_mon },
        { TAS5805M_REG_BCK_MON,        &out->bck_mon },
        { TAS5805M_REG_CLKDET_STATUS,  &out->clkdet_status },
        { TAS5805M_REG_DIG_VOL_CTL,    &out->dig_vol },
        { TAS5805M_REG_DIE_ID,         &out->die_id },
        { TAS5805M_REG_POWER_STATE,    &out->power_state },
        { TAS5805M_REG_AUTOMUTE_STATE, &out->automute_state },
        { TAS5805M_REG_CHAN_FAULT,     &out->chan_fault },
        { TAS5805M_REG_GLOBAL_FAULT1,  &out->global_fault1 },
        { TAS5805M_REG_GLOBAL_FAULT2,  &out->global_fault2 },
        { TAS5805M_REG_OT_WARNING,     &out->ot_warning }
    };
    static_assert(sizeof(reads) / sizeof(reads[0]) ==
                  sizeof(Tas5805mRegSnapshot) / sizeof(I2cRegVal),
                  "Every snapshot field must be read exactly once");

    for (size_t i = 0U; i < sizeof(reads) / sizeof(reads[0]); ++i) {
        const AmpError err = amp_read(ctx, reads[i].reg, reads[i].dst);
        if (err != AMP_OK) {
            return err;
        }
    }
    return AMP_OK;
}

NODISCARD AmpError Tas5805mAmp_read_reg(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    *out = (I2cRegVal){0};
    if (!ctx->is_powered || !ctx->is_attached) {
        return AMP_ERR_NOT_POWERED;
    }
    return amp_read(ctx, reg, out);
}

NODISCARD AmpError Tas5805mAmp_write_reg(Tas5805mAmp_Owned *ctx, Tas5805mReg reg, I2cRegVal val) {
    assert(ctx != NULL);
    if (!ctx->is_powered || !ctx->is_attached) {
        return AMP_ERR_NOT_POWERED;
    }
    return amp_write(ctx, reg, val);
}

void Tas5805mAmp_force_power_down(Tas5805mAmp_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized) {
        return;
    }
    (void)gpio_set_level((gpio_num_t)ctx->pdn_pin.pin, 0U);
    ctx->is_powered  = false;
    ctx->is_attached = false; /* Must re-attach (re-verify DIE_ID) after next power-up */
}

NODISCARD bool Tas5805mAmp_fault_pin_asserted(const Tas5805mAmp_Owned *ctx) {
    assert(ctx != NULL);
    if (!OptGpioPin_is_present(ctx->fault_pin)) {
        return false;
    }
    return gpio_get_level((gpio_num_t)ctx->fault_pin.pin) == 0;
}
