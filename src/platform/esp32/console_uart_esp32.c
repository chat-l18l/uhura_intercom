#include "platform/esp32/console_uart_esp32.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "sdkconfig.h"

#include <stdio.h>

static_assert(CONSOLE_UART_RX_BUFFER_BYTES > 128U, "IDF requires rx buffer > UART FIFO (128 B)");

NODISCARD ConsoleUartError ConsoleUart_init(ConsoleUart_Owned *ctx) {
    assert(ctx != NULL);
    *ctx = (ConsoleUart_Owned){ .port = (uint8_t)CONFIG_ESP_CONSOLE_UART_NUM };

    (void)fflush(stdout);
    const esp_err_t err = uart_driver_install((uart_port_t)ctx->port,
                                              (int)CONSOLE_UART_RX_BUFFER_BYTES,
                                              0, 0, NULL, 0);
    if (err != ESP_OK) {
        return CONSOLE_UART_ERR_DRIVER_INSTALL;
    }
    uart_vfs_dev_use_driver((int)ctx->port); /* stdout/stdin now via the driver */

    ctx->is_initialized = true;
    return CONSOLE_UART_OK;
}

NODISCARD bool ConsoleUart_poll_key(ConsoleUart_Owned *ctx, ConsoleKey *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    *out = (ConsoleKey){0};
    if (!ctx->is_initialized) {
        return false;
    }
    uint8_t byte = 0U;
    const int n = uart_read_bytes((uart_port_t)ctx->port, &byte, 1U, 0U);
    if (n != 1) {
        return false;
    }
    out->ch = (char)byte;
    return true;
}
