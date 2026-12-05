#include "platform/esp32/console_uart_esp32.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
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

enum {
    LINE_POLL_MS = 10U,
    KEY_BACKSPACE = 0x08,
    KEY_DELETE    = 0x7F,
    KEY_ESCAPE    = 0x1B
};

NODISCARD ConsoleLineStatus ConsoleUart_read_line(
    ConsoleUart_Owned  *ctx,
    ConsoleLineParams   params,
    ConsoleLine_Owned  *out
) {
    assert(ctx != NULL);
    assert(out != NULL);
    assert(params.timeout.ms > 0U);
    *out = (ConsoleLine_Owned){0};
    if (!ctx->is_initialized) {
        return CONSOLE_LINE_CANCELLED;
    }

    const int64_t deadline = esp_timer_get_time() + (int64_t)params.timeout.ms * 1000;
    while (esp_timer_get_time() < deadline) { /* Bounded by the timeout */
        uint8_t c = 0U;
        const int n = uart_read_bytes((uart_port_t)ctx->port, &c, 1U, pdMS_TO_TICKS(LINE_POLL_MS));
        if (n != 1) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            printf("\n");
            (void)fflush(stdout);
            return CONSOLE_LINE_OK;
        }
        if (c == KEY_ESCAPE) {
            ConsoleLine_wipe(out);
            printf(" [geannuleerd]\n");
            (void)fflush(stdout);
            return CONSOLE_LINE_CANCELLED;
        }
        if (c == KEY_BACKSPACE || c == KEY_DELETE) {
            if (out->len > 0U) {
                out->len = (uint8_t)(out->len - 1U);
                out->text[out->len] = '\0';
                printf("\b \b");
                (void)fflush(stdout);
            }
            continue;
        }
        if (c < 0x20U || c > 0x7EU || out->len >= CONSOLE_LINE_MAX_CHARS) {
            continue; /* Ignore control chars and overflow */
        }
        out->text[out->len] = (char)c;
        out->len = (uint8_t)(out->len + 1U);
        (void)putchar((params.echo == CONSOLE_ECHO_MASKED) ? '*' : (int)c);
        (void)fflush(stdout);
    }
    ConsoleLine_wipe(out);
    printf(" [time-out]\n");
    (void)fflush(stdout);
    return CONSOLE_LINE_TIMEOUT;
}

void ConsoleLine_wipe(ConsoleLine_Owned *line) {
    assert(line != NULL);
    volatile uint8_t *b = (volatile uint8_t *)line;
    for (size_t i = 0U; i < sizeof(*line); ++i) {
        b[i] = 0U;
    }
}

NODISCARD ByteSlice_Loaned ConsoleLine_loan(const ConsoleLine_Owned *line) {
    assert(line != NULL);
    return (ByteSlice_Loaned){ .data = (const uint8_t *)line->text, .len = line->len };
}
