#ifndef UHURA_PLATFORM_ESP32_CONSOLE_UART_H
#define UHURA_PLATFORM_ESP32_CONSOLE_UART_H

#include "core/types.h"

/* =========================================================================
 * Non-Blocking UART0 Console Input for the Bring-Up Menu (AGENTS.md Rule 2/4)
 *
 * Installs the ESP-IDF UART driver once at boot on the console port (USB-C
 * CH340C, 115200 baud) and routes stdio through it, so single key presses can
 * be polled without blocking the 20 ms supervision loop. The driver's internal
 * buffers are allocated once during init and never freed (Rule 1: init only).
 * ========================================================================= */

enum {
    CONSOLE_UART_RX_BUFFER_BYTES = 256U /* IDF minimum is > 128 (UART FIFO size) */
};

typedef struct { char ch; } ConsoleKey;

typedef enum {
    CONSOLE_UART_OK = 0,
    CONSOLE_UART_ERR_DRIVER_INSTALL
} ConsoleUartError;

typedef struct {
    uint8_t port;
    bool    is_initialized;
} ConsoleUart_Owned;

NODISCARD ConsoleUartError ConsoleUart_init(ConsoleUart_Owned *ctx);

/* Returns true and fills *out if a key was received; never blocks. */
NODISCARD bool ConsoleUart_poll_key(ConsoleUart_Owned *ctx, ConsoleKey *out);

#endif /* UHURA_PLATFORM_ESP32_CONSOLE_UART_H */
