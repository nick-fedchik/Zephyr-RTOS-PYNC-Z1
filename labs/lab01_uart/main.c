#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/regs/uart.h"
#include "hardware/structs/uart.h"

/*
 * Lab 01: UART Hardware Flow Control (RTS/CTS), FIFO Overrun & Baud Rate Drift
 * Target: Waveshare RP2040-Zero
 *
 * Wiring (3.3V CMOS):
 *   GP0 (UART0_TX)  -> GP5 (UART1_RX)   [LogicTracer CH1: GP2]
 *   GP7 (UART1_RTS) -> GP2 (UART0_CTS)  [LogicTracer CH2: GP3]
 *   GP8 (Marker)    -> CPU stall / FE   [LogicTracer CH3: GP4]
 */

#define PIN_U0_TX   0
#define PIN_U0_RX   1
#define PIN_U0_CTS  2
#define PIN_U0_RTS  3

#define PIN_U1_TX   4
#define PIN_U1_RX   5
#define PIN_U1_CTS  6
#define PIN_U1_RTS  7

#define PIN_MARKER  8

#define FAST_BAUD   2000000
#define DRIFT_BAUD  115200
#define BURST_LEN   256

static void setup_uarts(uint32_t baud0, uint32_t baud1, bool flow_ctrl)
{
    uart_deinit(uart0);
    uart_deinit(uart1);

    uint32_t actual0 = uart_init(uart0, baud0);
    uint32_t actual1 = uart_init(uart1, baud1);
    (void)actual0;
    (void)actual1;

    gpio_set_function(PIN_U0_TX, GPIO_FUNC_UART);
    gpio_set_function(PIN_U0_RX, GPIO_FUNC_UART);
    gpio_set_function(PIN_U1_TX, GPIO_FUNC_UART);
    gpio_set_function(PIN_U1_RX, GPIO_FUNC_UART);

    if (flow_ctrl) {
        gpio_set_function(PIN_U0_CTS, GPIO_FUNC_UART);
        gpio_set_function(PIN_U0_RTS, GPIO_FUNC_UART);
        gpio_set_function(PIN_U1_CTS, GPIO_FUNC_UART);
        gpio_set_function(PIN_U1_RTS, GPIO_FUNC_UART);
    } else {
        /* Keep RTS idle-low (active low) or high-Z when flow control is off */
        gpio_init(PIN_U0_CTS);
        gpio_set_dir(PIN_U0_CTS, GPIO_IN);
        gpio_init(PIN_U1_RTS);
        gpio_set_dir(PIN_U1_RTS, GPIO_OUT);
        gpio_put(PIN_U1_RTS, 0);
    }

    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_format(uart1, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart0, true);
    uart_set_fifo_enabled(uart1, true);
    uart_set_hw_flow(uart0, flow_ctrl, flow_ctrl);
    uart_set_hw_flow(uart1, flow_ctrl, flow_ctrl);

    /* Clear any sticky error flags on UART1 */
    uart_get_hw(uart1)->rsr = 0xFF;
}

static void drain_uart1(void)
{
    while (uart_is_readable(uart1)) {
        (void)uart_getc(uart1);
    }
    uart_get_hw(uart1)->rsr = 0xFF;
}

static void run_fifo_test(bool use_flow_ctrl)
{
    setup_uarts(FAST_BAUD, FAST_BAUD, use_flow_ctrl);
    drain_uart1();
    sleep_ms(5);

    printf("\n=== TEST: 2 Mbaud %d-byte burst | Flow Control (RTS/CTS): %s ===\n",
           BURST_LEN, use_flow_ctrl ? "ON" : "OFF");

    uint8_t rx_buf[BURST_LEN];
    size_t tx_idx = 0;
    size_t rx_idx = 0;
    bool stalled = false;
    uint32_t oe_count = 0;
    uint32_t fe_count = 0;

    absolute_time_t t_start = get_absolute_time();

    while (tx_idx < BURST_LEN || uart_is_readable(uart1) || !uart_is_writable(uart0)) {
        /* Feed TX FIFO (32 bytes deep on PL011) */
        while (tx_idx < BURST_LEN && uart_is_writable(uart0)) {
            uart_get_hw(uart0)->dr = (uint8_t)(tx_idx & 0xFF);
            tx_idx++;
        }

        /* Simulate a 1.0 ms critical section / CPU stall after 40 bytes sent */
        if (!stalled && tx_idx >= 40) {
            stalled = true;
            gpio_put(PIN_MARKER, 1);
            sleep_us(1000);
            gpio_put(PIN_MARKER, 0);
        }

        /* Drain RX FIFO */
        while (uart_is_readable(uart1)) {
            uint32_t dr = uart_get_hw(uart1)->dr;
            if (dr & UART_UARTDR_OE_BITS) oe_count++;
            if (dr & UART_UARTDR_FE_BITS) fe_count++;
            if (rx_idx < BURST_LEN) {
                rx_buf[rx_idx++] = (uint8_t)(dr & 0xFF);
            }
        }

        if (absolute_time_diff_us(t_start, get_absolute_time()) > 50000) {
            break;
        }
    }

    /* Final drain after TX shifts out */
    sleep_ms(2);
    while (uart_is_readable(uart1)) {
        uint32_t dr = uart_get_hw(uart1)->dr;
        if (dr & UART_UARTDR_OE_BITS) oe_count++;
        if (dr & UART_UARTDR_FE_BITS) fe_count++;
        if (rx_idx < BURST_LEN) {
            rx_buf[rx_idx++] = (uint8_t)(dr & 0xFF);
        }
    }

    int64_t elapsed_us = absolute_time_diff_us(t_start, get_absolute_time()) - 2000;
    size_t mismatches = 0;
    for (size_t i = 0; i < rx_idx; i++) {
        if (rx_buf[i] != (uint8_t)(i & 0xFF)) {
            mismatches++;
        }
    }

    printf("TX sent: %u bytes | RX received: %u bytes | Lost: %u bytes\n",
           (unsigned)tx_idx, (unsigned)rx_idx, (unsigned)(tx_idx - rx_idx));
    printf("PL011 Overrun Errors (OE): %u | Framing Errors (FE): %u | Data mismatches: %u\n",
           (unsigned)oe_count, (unsigned)fe_count, (unsigned)mismatches);
    printf("Elapsed: %lld us\n", (long long)elapsed_us);
}

static void run_baud_drift_test(void)
{
    printf("\n=== TEST: Baud Rate Drift Tolerance (RX fixed @ %d baud) ===\n", DRIFT_BAUD);
    printf("Offset %% | TX Actual Baud | RX Bytes | Framing Errors (FE) | Status\n");
    printf("---------+----------------+----------+---------------------+--------\n");

    const char *pattern = "U5U5"; /* 0x55, 0x35 alternating edges */

    for (int pct_x10 = -65; pct_x10 <= 65; pct_x10 += 5) {
        int32_t target_baud = DRIFT_BAUD + (DRIFT_BAUD * pct_x10) / 1000;
        setup_uarts((uint32_t)target_baud, DRIFT_BAUD, false);
        drain_uart1();
        sleep_ms(2);

        uint32_t fe_count = 0;
        uint32_t rx_count = 0;
        bool ok = true;

        for (int i = 0; i < 4; i++) {
            uart_putc_raw(uart0, pattern[i]);
        }
        uart_tx_wait_blocking(uart0);
        sleep_ms(2);

        while (uart_is_readable(uart1)) {
            uint32_t dr = uart_get_hw(uart1)->dr;
            uint8_t b = (uint8_t)(dr & 0xFF);
            if (dr & UART_UARTDR_FE_BITS) {
                fe_count++;
                ok = false;
            }
            if (rx_count < 4 && b != (uint8_t)pattern[rx_count]) {
                ok = false;
            }
            rx_count++;
        }

        if (rx_count != 4) ok = false;
        gpio_put(PIN_MARKER, ok ? 0 : 1);

        printf("%+5.1f%%   | %14lu | %8u | %19u | %s\n",
               pct_x10 / 10.0, (unsigned long)target_baud,
               (unsigned)rx_count, (unsigned)fe_count,
               ok ? "OK" : "FAIL (FE/Mismatch)");
        sleep_ms(2);
    }
    gpio_put(PIN_MARKER, 0);
}

int main(void)
{
    stdio_init_all();

    gpio_init(PIN_MARKER);
    gpio_set_dir(PIN_MARKER, GPIO_OUT);
    gpio_put(PIN_MARKER, 0);

    /* Wait briefly for USB CDC */
    sleep_ms(1500);

    printf("\nLab 01: UART Overrun, Hardware Flow Control (RTS/CTS) & Baud Drift\n");
    printf("Commands: [1] 2 Mbaud NO RTS/CTS  [2] 2 Mbaud WITH RTS/CTS  [3] Baud Drift\n");

    while (true) {
        int ch = getchar_timeout_us(100000);
        if (ch == '1') {
            run_fifo_test(false);
        } else if (ch == '2') {
            run_fifo_test(true);
        } else if (ch == '3') {
            run_baud_drift_test();
        } else if (ch == 'h' || ch == '?') {
            printf("Commands: [1] 2 Mbaud NO RTS/CTS  [2] 2 Mbaud WITH RTS/CTS  [3] Baud Drift\n");
        }
    }
}
