#include "platform/esp32/i2c_bus_esp32.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "sdkconfig.h"

#include <string.h>

enum {
    I2C_ADDR_FIRST_VALID = 0x08U,
    I2C_ADDR_LAST_VALID  = 0x77U
};

static_assert(I2C_ADDR_LAST_VALID - I2C_ADDR_FIRST_VALID + 1U == 112U,
              "Scanner must cover exactly the 112 non-reserved 7-bit addresses");

NODISCARD static bool i2c_addr_is_valid(I2cAddr7 addr) {
    return (addr.addr7 >= I2C_ADDR_FIRST_VALID) && (addr.addr7 <= I2C_ADDR_LAST_VALID);
}

NODISCARD static int i2c_timeout_to_idf_ms(DurationMs timeout) {
    assert(timeout.ms >= UHURA_I2C_TIMEOUT_MIN_MS);
    assert(timeout.ms <= UHURA_I2C_TIMEOUT_MAX_MS);
    return (int)timeout.ms;
}

/* Returns true (and consumes one) if a bring-up fault is pending on this device */
NODISCARD static bool consume_injected_fault(I2cDevice_Owned *dev) {
#if defined(CONFIG_UHURA_I2C_FAULT_INJECTION)
    if (dev->injected_faults > 0U) {
        dev->injected_faults = (uint8_t)(dev->injected_faults - 1U);
        ++dev->nack_count;
        return true;
    }
#else
    (void)dev;
#endif
    return false;
}

#if defined(CONFIG_UHURA_I2C_FAULT_INJECTION)
void I2cDevice_inject_faults(I2cDevice_Owned *dev, I2cFaultCount faults) {
    assert(dev != NULL);
    dev->injected_faults = faults.count;
}
#endif

NODISCARD I2cBusError I2cBus_init(
    I2cBus_Owned          *ctx,
    const BoardDescriptor *board
) {
    assert(ctx != NULL);
    assert(board != NULL);

    *ctx = (I2cBus_Owned){0};

    if (!OptGpioPin_is_present(board->i2c_sda) || !OptGpioPin_is_present(board->i2c_scl)) {
        return I2C_BUS_ERR_NOT_PRESENT;
    }

    if (board->forbid_gpio16_17) {
        if (board->i2c_sda.pin == 16 || board->i2c_sda.pin == 17 ||
            board->i2c_scl.pin == 16 || board->i2c_scl.pin == 17) {
            return I2C_BUS_ERR_INVALID_ARG;
        }
    }

    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port                     = I2C_NUM_0,
        .sda_io_num                   = (gpio_num_t)board->i2c_sda.pin,
        .scl_io_num                   = (gpio_num_t)board->i2c_scl.pin,
        .clk_source                   = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt            = 7U,
        .intr_priority                = 0,
        .trans_queue_depth            = 0,
        .flags = {
            .enable_internal_pullup   = board->i2c_enable_internal_pullups ? 1U : 0U,
            .allow_pd                 = 0U
        }
    };

    i2c_master_bus_handle_t handle = NULL;
    const esp_err_t err = i2c_new_master_bus(&bus_cfg, &handle);
    if (err != ESP_OK || handle == NULL) {
        return I2C_BUS_ERR_INIT_FAILED;
    }

    ctx->idf_bus_handle = (void *)handle;
    ctx->clock          = (board->i2c_clock.hz > 0U) ? board->i2c_clock : (I2cClockHz){ .hz = 100000U };
    ctx->error_count    = 0U;
    ctx->is_initialized = true;
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cBus_probe_addr(
    I2cBus_Owned *ctx,
    I2cAddr7      addr,
    DurationMs    timeout
) {
    assert(ctx != NULL);
    if (!ctx->is_initialized || ctx->idf_bus_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }
    if (!i2c_addr_is_valid(addr)) {
        return I2C_BUS_ERR_INVALID_ARG;
    }

    i2c_master_bus_handle_t handle = (i2c_master_bus_handle_t)ctx->idf_bus_handle;
    const esp_err_t err =
        i2c_master_probe(handle, (uint16_t)addr.addr7, i2c_timeout_to_idf_ms(timeout));
    if (err != ESP_OK) {
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cBus_scan(
    I2cBus_Owned  *ctx,
    DurationMs     probe_timeout,
    I2cScanResult *out_result
) {
    assert(ctx != NULL);
    assert(out_result != NULL);

    *out_result = (I2cScanResult){0};

    if (!ctx->is_initialized || ctx->idf_bus_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }

    for (uint8_t a = I2C_ADDR_FIRST_VALID; a <= I2C_ADDR_LAST_VALID; ++a) {
        const I2cAddr7 candidate = { .addr7 = a };
        if (I2cBus_probe_addr(ctx, candidate, probe_timeout) == I2C_BUS_OK) {
            if (out_result->count < UHURA_I2C_SCAN_MAX_DEVICES) {
                out_result->found[out_result->count] = candidate;
                out_result->count = (uint8_t)(out_result->count + 1U);
            } else {
                out_result->truncated = true;
            }
        }
    }

    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cBus_add_device(
    I2cBus_Owned    *bus,
    I2cDevice_Owned *dev_out,
    I2cAddr7         addr
) {
    assert(bus != NULL);
    assert(dev_out != NULL);

    *dev_out = (I2cDevice_Owned){0};

    if (!bus->is_initialized || bus->idf_bus_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }
    if (!i2c_addr_is_valid(addr)) {
        return I2C_BUS_ERR_INVALID_ARG;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = (uint16_t)addr.addr7,
        .scl_speed_hz    = bus->clock.hz,
        .scl_wait_us     = 0U,
        .flags = {
            .disable_ack_check = 0U
        }
    };

    i2c_master_bus_handle_t bus_handle = (i2c_master_bus_handle_t)bus->idf_bus_handle;
    i2c_master_dev_handle_t dev_handle = NULL;
    const esp_err_t err = i2c_master_bus_add_device(bus_handle, &dev_cfg, &dev_handle);
    if (err != ESP_OK || dev_handle == NULL) {
        ++bus->error_count;
        return I2C_BUS_ERR_DEVICE_ADD;
    }

    dev_out->idf_dev_handle = (void *)dev_handle;
    dev_out->addr           = addr;
    dev_out->is_attached    = true;
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cDevice_write_reg8(
    I2cDevice_Owned *dev,
    I2cRegAddr       reg,
    I2cRegVal        val,
    DurationMs       timeout
) {
    assert(dev != NULL);
    if (!dev->is_attached || dev->idf_dev_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }

    if (consume_injected_fault(dev)) {
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }

    const uint8_t payload[2] = { reg.reg, val.val };
    i2c_master_dev_handle_t handle = (i2c_master_dev_handle_t)dev->idf_dev_handle;

    const esp_err_t err =
        i2c_master_transmit(handle, payload, sizeof(payload), i2c_timeout_to_idf_ms(timeout));
    if (err != ESP_OK) {
        ++dev->nack_count;
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cDevice_read_reg8(
    I2cDevice_Owned *dev,
    I2cRegAddr       reg,
    DurationMs       timeout,
    I2cRegVal       *out_val
) {
    assert(dev != NULL);
    assert(out_val != NULL);

    *out_val = (I2cRegVal){0};

    if (!dev->is_attached || dev->idf_dev_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }

    if (consume_injected_fault(dev)) {
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }

    const uint8_t reg_byte = reg.reg;
    uint8_t rx_byte        = 0U;
    i2c_master_dev_handle_t handle = (i2c_master_dev_handle_t)dev->idf_dev_handle;

    const esp_err_t err = i2c_master_transmit_receive(
        handle,
        &reg_byte,
        sizeof(reg_byte),
        &rx_byte,
        sizeof(rx_byte),
        i2c_timeout_to_idf_ms(timeout)
    );
    if (err != ESP_OK) {
        ++dev->nack_count;
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }

    out_val->val = rx_byte;
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cDevice_write_regs(
    I2cDevice_Owned *dev,
    I2cRegAddr       first,
    ByteSlice_Loaned data,
    DurationMs       timeout
) {
    assert(dev != NULL);
    assert(data.data != NULL);
    if ((data.len == 0U) || (data.len > UHURA_I2C_BURST_MAX_BYTES)) {
        return I2C_BUS_ERR_INVALID_ARG;
    }
    if (!dev->is_attached || dev->idf_dev_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }
    if (consume_injected_fault(dev)) {
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }

    uint8_t payload[1U + UHURA_I2C_BURST_MAX_BYTES];
    payload[0] = first.reg;
    memcpy(&payload[1], data.data, data.len);
    i2c_master_dev_handle_t handle = (i2c_master_dev_handle_t)dev->idf_dev_handle;

    const esp_err_t err = i2c_master_transmit(handle, payload, 1U + data.len, i2c_timeout_to_idf_ms(timeout));
    if (err != ESP_OK) {
        ++dev->nack_count;
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }
    return I2C_BUS_OK;
}

NODISCARD I2cBusError I2cDevice_read_regs(
    I2cDevice_Owned    *dev,
    I2cRegAddr          first,
    ByteSliceMut_Loaned out,
    DurationMs          timeout
) {
    assert(dev != NULL);
    assert(out.data != NULL);
    if ((out.capacity == 0U) || (out.capacity > UHURA_I2C_BURST_MAX_BYTES)) {
        return I2C_BUS_ERR_INVALID_ARG;
    }
    memset(out.data, 0, out.capacity);
    if (!dev->is_attached || dev->idf_dev_handle == NULL) {
        return I2C_BUS_ERR_NOT_INITIALIZED;
    }
    if (consume_injected_fault(dev)) {
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }

    const uint8_t reg_byte = first.reg;
    i2c_master_dev_handle_t handle = (i2c_master_dev_handle_t)dev->idf_dev_handle;
    const esp_err_t err = i2c_master_transmit_receive(
        handle, &reg_byte, sizeof(reg_byte), out.data, out.capacity, i2c_timeout_to_idf_ms(timeout));
    if (err != ESP_OK) {
        ++dev->nack_count;
        return I2C_BUS_ERR_NACK_OR_TIMEOUT;
    }
    return I2C_BUS_OK;
}
