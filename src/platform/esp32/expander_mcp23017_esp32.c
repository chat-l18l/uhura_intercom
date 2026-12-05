#include "platform/esp32/expander_mcp23017_esp32.h"

#include <string.h>

static const DurationMs k_timeout = { .ms = MCP23017_I2C_TIMEOUT_MS };

static_assert(MCP23017_REG_OLATA == MCP23017_REG_GPIOA + 2U, "Table 3-1: OLATA follows GPIOB");
static_assert((uint32_t)MCP23017_I2C_TIMEOUT_MS >= (uint32_t)UHURA_I2C_TIMEOUT_MIN_MS, "I2C timeout must be explicit");

/* Port pair as a 2-byte burst: low byte = port A, high byte = port B */
NODISCARD static I2cBusError write_pair(Mcp23017_Owned *ctx, uint8_t reg_a, ExpanderPortBits v) {
    const uint8_t bytes[2] = { (uint8_t)(v.bits & 0xFFU), (uint8_t)(v.bits >> 8) };
    return I2cDevice_write_regs(&ctx->dev, (I2cRegAddr){ .reg = reg_a },
                                (ByteSlice_Loaned){ .data = bytes, .len = sizeof(bytes) }, k_timeout);
}

NODISCARD static I2cBusError read_pair(Mcp23017_Owned *ctx, uint8_t reg_a, ExpanderPortBits *out) {
    uint8_t bytes[2] = { 0U, 0U };
    const I2cBusError err = I2cDevice_read_regs(&ctx->dev, (I2cRegAddr){ .reg = reg_a },
        (ByteSliceMut_Loaned){ .data = bytes, .len = 0U, .capacity = sizeof(bytes) }, k_timeout);
    out->bits = (uint16_t)((uint16_t)bytes[0] | (uint16_t)((uint16_t)bytes[1] << 8));
    return err;
}

/* Full configuration in the safe order; ends with an IODIR read-back */
NODISCARD static Mcp23017Error configure(Mcp23017_Owned *ctx) {
    ctx->is_configured = false;

    const PanelRegisterImage *img = &ctx->image;
    if (I2cDevice_write_reg8(&ctx->dev, (I2cRegAddr){ .reg = MCP23017_REG_IOCON },
                             (I2cRegVal){ .val = MCP23017_IOCON_VALUE }, k_timeout) != I2C_BUS_OK) {
        return MCP23017_ERR_IO;
    }
    if ((write_pair(ctx, MCP23017_REG_OLATA, img->olat_idle) != I2C_BUS_OK) ||
        (write_pair(ctx, MCP23017_REG_GPPUA, img->gppu) != I2C_BUS_OK) ||
        (write_pair(ctx, MCP23017_REG_IPOLA, (ExpanderPortBits){ .bits = 0U }) != I2C_BUS_OK) ||
        (write_pair(ctx, MCP23017_REG_GPINTENA, (ExpanderPortBits){ .bits = 0U }) != I2C_BUS_OK) ||
        (write_pair(ctx, MCP23017_REG_IODIRA, img->iodir) != I2C_BUS_OK)) {
        return MCP23017_ERR_IO;
    }

    ExpanderPortBits iodir = { 0U };
    if (read_pair(ctx, MCP23017_REG_IODIRA, &iodir) != I2C_BUS_OK) {
        return MCP23017_ERR_IO;
    }
    if (iodir.bits != img->iodir.bits) {
        return MCP23017_ERR_VERIFY;
    }
    ctx->olat_shadow   = img->olat_idle;
    ctx->is_configured = true;
    return MCP23017_OK;
}

NODISCARD Mcp23017Error Mcp23017_init(
    Mcp23017_Owned    *ctx,
    I2cBus_Owned      *bus,
    const PanelPinMap *map,
    I2cAddr7           addr
) {
    assert(ctx != NULL);
    assert(bus != NULL);
    assert(map != NULL);

    memset(ctx, 0, sizeof(*ctx));
    if (PanelPinMap_validate(map) != PANEL_MAP_OK) {
        return MCP23017_ERR_BAD_MAP;
    }
    ctx->image = PanelPinMap_register_image(map);

    if (I2cBus_probe_addr(bus, addr, k_timeout) != I2C_BUS_OK) {
        return MCP23017_ERR_NOT_PRESENT;
    }
    if (I2cBus_add_device(bus, &ctx->dev, addr) != I2C_BUS_OK) {
        return MCP23017_ERR_IO;
    }
    ctx->is_initialized = true;
    return configure(ctx);
}

NODISCARD Mcp23017Error Mcp23017_read_port(Mcp23017_Owned *ctx, ExpanderPortBits *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    *out = (ExpanderPortBits){ .bits = 0xFFFFU }; /* Idle = nothing pressed (active LOW) */
    if (!ctx->is_initialized || !ctx->is_configured) {
        return MCP23017_ERR_NOT_INITIALIZED;
    }
    ExpanderPortBits v = { 0U };
    if (read_pair(ctx, MCP23017_REG_GPIOA, &v) != I2C_BUS_OK) {
        ++ctx->read_errors;
        return MCP23017_ERR_IO;
    }
    *out = v;
    return MCP23017_OK;
}

NODISCARD Mcp23017Error Mcp23017_write_latch(Mcp23017_Owned *ctx, ExpanderPortBits olat) {
    assert(ctx != NULL);
    if (!ctx->is_initialized || !ctx->is_configured) {
        return MCP23017_ERR_NOT_INITIALIZED;
    }
    if (olat.bits == ctx->olat_shadow.bits) {
        return MCP23017_OK;
    }
    if (write_pair(ctx, MCP23017_REG_OLATA, olat) != I2C_BUS_OK) {
        ++ctx->write_errors;
        return MCP23017_ERR_IO;
    }
    ctx->olat_shadow = olat;
    return MCP23017_OK;
}

NODISCARD Mcp23017CheckResult Mcp23017_check(Mcp23017_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized) {
        return MCP23017_CHECK_FAILED;
    }
    ExpanderPortBits iodir = { 0U };
    if (ctx->is_configured && (read_pair(ctx, MCP23017_REG_IODIRA, &iodir) == I2C_BUS_OK) &&
        (iodir.bits == ctx->image.iodir.bits)) {
        return MCP23017_CHECK_OK;
    }
    /* Reset (IODIR back at 0xFFFF), unplugged, or never configured: set up again.
     * Keep the current latch (MIC LED state) instead of the idle image. */
    const ExpanderPortBits keep = ctx->olat_shadow;
    if (configure(ctx) != MCP23017_OK) {
        return MCP23017_CHECK_FAILED;
    }
    ++ctx->reconfigs;
    if (keep.bits != ctx->olat_shadow.bits) {
        (void)Mcp23017_write_latch(ctx, keep);
    }
    return MCP23017_CHECK_RECONFIGURED;
}

NODISCARD const char *Mcp23017Error_name(Mcp23017Error err) {
    switch (err) {
        case MCP23017_OK:                  return "ok";
        case MCP23017_ERR_NOT_PRESENT:     return "niet gevonden (geen ACK)";
        case MCP23017_ERR_BAD_MAP:         return "ongeldige pintabel in boardprofiel";
        case MCP23017_ERR_IO:              return "I2C-fout (NACK/timeout)";
        case MCP23017_ERR_VERIFY:          return "IODIR terugleescontrole mislukt";
        case MCP23017_ERR_NOT_INITIALIZED: return "niet geconfigureerd";
        default:                           return "?";
    }
}
