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

enum {
    CONSOLE_LINE_MAX_CHARS = 95U
};

typedef enum {
    CONSOLE_ECHO_PLAIN  = 0,
    CONSOLE_ECHO_MASKED = 1  /* Passwords / PIN: echo '*' */
} ConsoleEchoMode;

typedef enum {
    CONSOLE_LINE_OK = 0,
    CONSOLE_LINE_TIMEOUT,
    CONSOLE_LINE_CANCELLED   /* ESC pressed */
} ConsoleLineStatus;

typedef struct {
    ConsoleEchoMode echo;
    DurationMs      timeout;   /* Whole line, bounded */
} ConsoleLineParams;

/* May hold a secret (passphrase/PIN): wipe with ConsoleLine_wipe() after use */
typedef struct {
    char    text[CONSOLE_LINE_MAX_CHARS + 1U];
    uint8_t len;
} ConsoleLine_Owned;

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

/* Blocking (bounded) line input: printable ASCII, Backspace edits, Enter ends,
 * ESC cancels. Used only for local configuration in the bring-up menu. */
NODISCARD ConsoleLineStatus ConsoleUart_read_line(
    ConsoleUart_Owned  *ctx,
    ConsoleLineParams   params,
    ConsoleLine_Owned  *out
);

void ConsoleLine_wipe(ConsoleLine_Owned *line);

NODISCARD ByteSlice_Loaned ConsoleLine_loan(const ConsoleLine_Owned *line);

#endif /* UHURA_PLATFORM_ESP32_CONSOLE_UART_H */
