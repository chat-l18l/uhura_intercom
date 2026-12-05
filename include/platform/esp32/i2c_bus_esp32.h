#ifndef UHURA_PLATFORM_ESP32_I2C_BUS_H
#define UHURA_PLATFORM_ESP32_I2C_BUS_H

#include "platform/esp32/board_profile.h"

/* =========================================================================
 * Shared I2C Master Bus Owner & Scanner (AGENTS.md Rule 2, 3, 4 & 7)
 *
 * Single owner of the board's shared I2C bus (TAS5805M amp, optional
 * MCP23017 GPIO expander, optional OLED). Uses ESP-IDF v5/v6 i2c_master
 * driver with zero dynamic user allocations and strict strong types.
 * ========================================================================= */

enum {
    UHURA_I2C_SCAN_MAX_DEVICES = 16U,
    UHURA_I2C_TIMEOUT_MIN_MS   = 1U,    /* Every transfer timeout must be explicit ... */
    UHURA_I2C_TIMEOUT_MAX_MS   = 1000U  /* ... and bounded (no silent defaults, Rule 5) */
};

typedef struct { uint8_t reg; } I2cRegAddr;
typedef struct { uint8_t val; } I2cRegVal;

typedef enum {
    I2C_BUS_OK = 0,
    I2C_BUS_ERR_NOT_PRESENT,
    I2C_BUS_ERR_INVALID_ARG,
    I2C_BUS_ERR_INIT_FAILED,
    I2C_BUS_ERR_DEVICE_ADD,
    I2C_BUS_ERR_NACK_OR_TIMEOUT,
    I2C_BUS_ERR_NOT_INITIALIZED
} I2cBusError;

typedef struct {
    I2cAddr7 found[UHURA_I2C_SCAN_MAX_DEVICES];
    uint8_t  count;
    bool     truncated; /* More than UHURA_I2C_SCAN_MAX_DEVICES devices answered */
} I2cScanResult;

typedef struct {
    void       *idf_bus_handle; /* Opaque i2c_master_bus_handle_t */
    I2cClockHz  clock;
    uint32_t    error_count;
    bool        is_initialized;
} I2cBus_Owned;

typedef struct { uint8_t count; } I2cFaultCount;

typedef struct {
    void     *idf_dev_handle;   /* Opaque i2c_master_dev_handle_t */
    I2cAddr7  addr;
    uint32_t  nack_count;       /* Register transfers that failed (NACK / timeout) */
    uint8_t   injected_faults;  /* Bring-up only: next N transfers fail (A2.4 test) */
    bool      is_attached;
} I2cDevice_Owned;

NODISCARD I2cBusError I2cBus_init(
    I2cBus_Owned          *ctx,
    const BoardDescriptor *board
);

NODISCARD I2cBusError I2cBus_probe_addr(
    I2cBus_Owned *ctx,
    I2cAddr7      addr,
    DurationMs    timeout
);

NODISCARD I2cBusError I2cBus_scan(
    I2cBus_Owned  *ctx,
    DurationMs     probe_timeout,
    I2cScanResult *out_result
);

NODISCARD I2cBusError I2cBus_add_device(
    I2cBus_Owned    *bus,
    I2cDevice_Owned *dev_out,
    I2cAddr7         addr
);

NODISCARD I2cBusError I2cDevice_write_reg8(
    I2cDevice_Owned *dev,
    I2cRegAddr       reg,
    I2cRegVal        val,
    DurationMs       timeout
);

NODISCARD I2cBusError I2cDevice_read_reg8(
    I2cDevice_Owned *dev,
    I2cRegAddr       reg,
    DurationMs       timeout,
    I2cRegVal       *out_val
);

/* Burst access to consecutive registers (device auto-increments its register
 * pointer, e.g. MCP23017 with IOCON.BANK = 0 and SEQOP = 0: A/B pairs).
 * 1..UHURA_I2C_BURST_MAX_BYTES bytes, one bus transaction. */
enum { UHURA_I2C_BURST_MAX_BYTES = 4U };

NODISCARD I2cBusError I2cDevice_write_regs(
    I2cDevice_Owned *dev,
    I2cRegAddr       first,
    ByteSlice_Loaned data,
    DurationMs       timeout
);

NODISCARD I2cBusError I2cDevice_read_regs(
    I2cDevice_Owned    *dev,
    I2cRegAddr          first,
    ByteSliceMut_Loaned out, /* Reads exactly out.capacity bytes (zeroed on error) */
    DurationMs          timeout
);

/* Bring-up fault injection (A2.4): the next `faults` register transfers on this
 * device fail with I2C_BUS_ERR_NACK_OR_TIMEOUT without touching the bus.
 * Only implemented when CONFIG_UHURA_I2C_FAULT_INJECTION is set (Kconfig). */
void I2cDevice_inject_faults(I2cDevice_Owned *dev, I2cFaultCount faults);

#endif /* UHURA_PLATFORM_ESP32_I2C_BUS_H */
