#ifndef UHURA_PLATFORM_ESP32_EXPANDER_MCP23017_H
#define UHURA_PLATFORM_ESP32_EXPANDER_MCP23017_H

#include "core/panel_map.h"
#include "platform/esp32/i2c_bus_esp32.h"

/* =========================================================================
 * MCP23017 Button-Panel Expander on the shared I2C bus (Step B5b)
 *
 * Datasheet: docs/datasheets/microchip_mcp23017_datasheet.pdf (DS20001952D)
 *   Table 3-1 (IOCON.BANK = 0, the POR default): A/B registers are paired,
 *   so one 2-byte burst covers both ports (low byte = A, high byte = B):
 *     IODIR 00h/01h, IPOL 02h/03h, GPINTEN 04h/05h, IOCON 0Ah,
 *     GPPU 0Ch/0Dh, GPIO 12h/13h, OLAT 14h/15h.
 *   IOCON = 0x00: BANK = 0, MIRROR = 0, SEQOP = 0 (address pointer
 *   increments), DISSLW = 0, HAEN = 0, ODR = 0, INTPOL = 0.
 *
 * Init order (no LED flash, no output fighting a button):
 *   IOCON -> OLAT (all outputs HIGH = off) -> GPPU -> IPOL = 0 -> GPINTEN = 0
 *   -> IODIR, then IODIR is read back.
 *
 * Supervision: Mcp23017_check() (every ~1 s) reads IODIR back. A mismatch
 * means the chip was reset (brown-out, re-plugged): it is configured again.
 * Every failed read is reported, so the caller can release held buttons
 * (PanelInput_feed_lost) and the talk button can never stick.
 * ========================================================================= */

enum {
    MCP23017_REG_IODIRA   = 0x00U,
    MCP23017_REG_IPOLA    = 0x02U,
    MCP23017_REG_GPINTENA = 0x04U,
    MCP23017_REG_IOCON    = 0x0AU,
    MCP23017_REG_GPPUA    = 0x0CU,
    MCP23017_REG_GPIOA    = 0x12U,
    MCP23017_REG_OLATA    = 0x14U,
    MCP23017_IOCON_VALUE  = 0x00U,
    MCP23017_I2C_TIMEOUT_MS = 10U
};

typedef enum {
    MCP23017_OK = 0,
    MCP23017_ERR_NOT_PRESENT,     /* No ACK at the address */
    MCP23017_ERR_BAD_MAP,         /* Board pin map failed PanelPinMap_validate */
    MCP23017_ERR_IO,              /* NACK / timeout during a transfer */
    MCP23017_ERR_VERIFY,          /* IODIR read-back differs from what was written */
    MCP23017_ERR_NOT_INITIALIZED
} Mcp23017Error;

typedef enum {
    MCP23017_CHECK_OK = 0,
    MCP23017_CHECK_RECONFIGURED,  /* Chip had lost its config and was set up again */
    MCP23017_CHECK_FAILED         /* Unreadable or reconfiguration failed */
} Mcp23017CheckResult;

typedef struct {
    I2cDevice_Owned    dev;
    PanelRegisterImage image;
    ExpanderPortBits   olat_shadow;   /* Last latch written (writes only on change) */
    uint32_t           read_errors;
    uint32_t           write_errors;
    uint32_t           reconfigs;     /* Recovered chip resets */
    bool               is_configured;
    bool               is_initialized;
} Mcp23017_Owned;

/* Probes the address, attaches the device and configures it from the map */
NODISCARD Mcp23017Error Mcp23017_init(
    Mcp23017_Owned    *ctx,
    I2cBus_Owned      *bus,
    const PanelPinMap *map,
    I2cAddr7           addr
);

/* One 2-byte burst of GPIOA/GPIOB (about 0.5 ms at 100 kHz) */
NODISCARD Mcp23017Error Mcp23017_read_port(Mcp23017_Owned *ctx, ExpanderPortBits *out);

/* Writes OLATA/OLATB only when the value differs from the last write */
NODISCARD Mcp23017Error Mcp23017_write_latch(Mcp23017_Owned *ctx, ExpanderPortBits olat);

/* Reads IODIR back; reconfigures after a chip reset */
NODISCARD Mcp23017CheckResult Mcp23017_check(Mcp23017_Owned *ctx);

NODISCARD const char *Mcp23017Error_name(Mcp23017Error err);

#endif /* UHURA_PLATFORM_ESP32_EXPANDER_MCP23017_H */
