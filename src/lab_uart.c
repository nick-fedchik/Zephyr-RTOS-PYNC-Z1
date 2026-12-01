/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 01: UART Hardware Flow Control (RTS/CTS), FIFO Overrun & Baud Drift
 * Runs on PYNQ-Z1 under Zephyr RTOS using PMODA (TX) and PMODB (RX) MicroBlaze IOPs.
 *
 * Wiring (3.3V LVCMOS):
 *   PMOD JA Pin 1 (JA1, TX)     -> PMOD JB Pin 3 (JB3, RX)     [LogicTracer CH1: GP2]
 *   PMOD JB Pin 4 (JB4, RTS)    -> PMOD JA Pin 2 (JA2, CTS)    [LogicTracer CH2: GP3]
 *   PMOD JB Pin 7 (JB7, MARKER) -> LogicTracer CH3: GP4
 *   PMOD JA Pin 5 (GND)         -> LogicTracer Pin 3 (GND)
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_uart_fw.h"

#define PS_GPIO_PHYS    0xE000A000U
#define PMODA_BRAM_PHYS 0x40000000U
#define PMODB_BRAM_PHYS 0x42000000U

#define GPIO_DATA_2     0x048U
#define GPIO_DIRM_2     0x284U
#define GPIO_OEN_2      0x288U

#define MB_OFFSET       0x2000U
#define MB_CMD_IDLE     0U
#define MB_CMD_TX       1U
#define MB_CMD_RX       2U

struct iop_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t cycles_bit;
	volatile uint32_t count;
	volatile uint32_t flow_ctrl;
	volatile uint32_t stall_us;
	volatile uint32_t stall_at;
	volatile uint32_t oe_count;
	volatile uint32_t fe_count;
	volatile uint32_t cts_pauses;
	volatile uint32_t rw_addr;
	volatile uint32_t rw_val;
	volatile uint8_t buf[512];
};

static mm_reg_t ps_gpio_base;
static mm_reg_t pmoda_base;
static mm_reg_t pmodb_base;
static bool iop_mapped;

static const struct device *const fpga_dev = DEVICE_DT_GET(DT_NODELABEL(devcfg));

static int ensure_iop_ready(const struct shell *sh)
{
	if (fpga_get_status(fpga_dev) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "PL not active. Run 'pl loadfile' first.");
		return -ENODEV;
	}
	if (!iop_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&pmoda_base, PMODA_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		device_map(&pmodb_base, PMODB_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		iop_mapped = true;
	}
	return 0;
}

static int cmd_lab_uart_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_iop_ready(sh);
	if (err) {
		return err;
	}

	/* Hold PMODA (bit 0) and PMODB (bit 1) MicroBlaze in reset */
	sys_write32(0x7U, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_OEN_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_DATA_2);
	k_busy_wait(100);

	/* Load firmware into PMODA and PMODB BRAM */
	for (size_t i = 0; i < ARRAY_SIZE(mb_uart_fw); i++) {
		sys_write32(mb_uart_fw[i], pmoda_base + (i * 4U));
		sys_write32(mb_uart_fw[i], pmodb_base + (i * 4U));
	}

	/* Clear mailboxes */
	volatile struct iop_mailbox *mba = (volatile struct iop_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct iop_mailbox *mbb = (volatile struct iop_mailbox *)(pmodb_base + MB_OFFSET);
	mba->cmd = MB_CMD_IDLE;
	mba->status = 0U;
	mbb->cmd = MB_CMD_IDLE;
	mbb->status = 0U;

	/* Release reset */
	sys_write32(0x0U, ps_gpio_base + GPIO_DATA_2);
	k_msleep(5);

	shell_print(sh, "IOP PMODA (TX) and PMODB (RX) initialized (%u bytes fw)",
		    (unsigned)(ARRAY_SIZE(mb_uart_fw) * 4U));
	return 0;
}

static int cmd_lab_uart_fifo(const struct shell *sh, size_t argc, char **argv)
{
	int err = ensure_iop_ready(sh);
	if (err) {
		return err;
	}

	uint32_t fc = (argc > 1) ? strtoul(argv[1], NULL, 0) : 0U;
	uint32_t tx_len = 256U;
	uint32_t cyc_bit = 200U; /* 100 MHz / 200 = 500,000 baud (2.00 us/bit) */

	volatile struct iop_mailbox *mba = (volatile struct iop_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct iop_mailbox *mbb = (volatile struct iop_mailbox *)(pmodb_base + MB_OFFSET);

	/* Prepare RX on PMODB */
	mbb->cycles_bit = cyc_bit;
	mbb->flow_ctrl = fc ? 1U : 0U;
	mbb->stall_us = 2500U; /* 2.5 ms CPU stall (> 64B * 20 us = 1.28 ms FIFO capacity) */
	mbb->stall_at = 20U;
	mbb->oe_count = 0U;
	mbb->fe_count = 0U;
	mbb->count = 0U;
	mbb->status = 0U;
	mbb->cmd = MB_CMD_RX;

	k_msleep(2);

	/* Prepare TX on PMODA */
	for (uint32_t i = 0; i < tx_len; i++) {
		mba->buf[i] = (uint8_t)(i & 0xFFU);
	}
	mba->cycles_bit = cyc_bit;
	mba->count = tx_len;
	mba->flow_ctrl = fc ? 1U : 0U;
	mba->cts_pauses = 0U;
	mba->status = 0U;
	mba->cmd = MB_CMD_TX;

	/* Wait for completion */
	for (int t = 0; t < 200; t++) {
		if (mba->status == 2U && mbb->status == 2U) {
			break;
		}
		k_msleep(5);
	}

	uint32_t rx_n = mbb->count;
	uint32_t mismatch = 0U;
	for (uint32_t i = 0; i < rx_n && i < tx_len; i++) {
		if (mbb->buf[i] != (uint8_t)(i & 0xFFU)) {
			mismatch++;
		}
	}

	shell_print(sh, "=== LAB 01: 500 kbaud %u-byte burst | RTS/CTS: %s ===",
		    tx_len, fc ? "ON" : "OFF");
	shell_print(sh, "TX sent: %u | RX received: %u | Lost: %u",
		    tx_len, rx_n, (tx_len > rx_n) ? (tx_len - rx_n) : 0U);
	shell_print(sh, "Overrun Errors (OE): %u | Framing Errors (FE): %u | CTS pauses: %u | Mismatch: %u",
		    mbb->oe_count, mbb->fe_count, mba->cts_pauses, mismatch);

	return 0;
}

static int cmd_lab_uart_drift(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_iop_ready(sh);
	if (err) {
		return err;
	}

	volatile struct iop_mailbox *mba = (volatile struct iop_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct iop_mailbox *mbb = (volatile struct iop_mailbox *)(pmodb_base + MB_OFFSET);

	const uint32_t rx_cyc = 868U; /* 100 MHz / 868 = 115,207 baud */
	const uint8_t pat[4] = { 0x55U, 0x35U, 0x55U, 0x35U };

	shell_print(sh, "=== LAB 01: Baud Rate Drift (RX fixed @ 115,200 baud) ===");
	shell_print(sh, "Offset %% | TX Baud | RX Bytes | FE | Status");

	for (int pct_x10 = -65; pct_x10 <= 65; pct_x10 += 5) {
		int32_t tx_baud = 115200 + (115200 * pct_x10) / 1000;
		uint32_t tx_cyc = (uint32_t)(100000000 / tx_baud);

		mbb->cycles_bit = rx_cyc;
		mbb->flow_ctrl = 0U;
		mbb->stall_us = 0U;
		mbb->oe_count = 0U;
		mbb->fe_count = 0U;
		mbb->count = 0U;
		mbb->status = 0U;
		mbb->cmd = MB_CMD_RX;
		k_msleep(2);

		for (int i = 0; i < 4; i++) {
			mba->buf[i] = pat[i];
		}
		mba->cycles_bit = tx_cyc;
		mba->count = 4U;
		mba->flow_ctrl = 0U;
		mba->status = 0U;
		mba->cmd = MB_CMD_TX;

		for (int t = 0; t < 100; t++) {
			if (mba->status == 2U && mbb->status == 2U) {
				break;
			}
			k_msleep(2);
		}

		bool ok = (mbb->count == 4U && mbb->fe_count == 0U);
		for (uint32_t i = 0; i < 4U && ok; i++) {
			if (mbb->buf[i] != pat[i]) {
				ok = false;
			}
		}

		shell_print(sh, "%s%d.%d%% | %7d | %8u | %2u | %s",
			    (pct_x10 < 0) ? "-" : "+",
			    abs(pct_x10) / 10, abs(pct_x10) % 10,
			    (int)tx_baud, mbb->count, mbb->fe_count,
			    ok ? "OK" : "FAIL (FE/Mismatch)");
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lab_uart,
	SHELL_CMD_ARG(init, NULL, "Load PMODA/PMODB IOP UART firmware", cmd_lab_uart_init, 1, 0),
	SHELL_CMD_ARG(fifo, NULL, "Run 2 Mbaud FIFO test: fifo <0=no_fc | 1=rts_cts>", cmd_lab_uart_fifo, 1, 1),
	SHELL_CMD_ARG(drift, NULL, "Run 115200 baud drift tolerance sweep", cmd_lab_uart_drift, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lab,
	SHELL_CMD_ARG(uart, &sub_lab_uart, "Lab 01: UART Overrun, RTS/CTS & Baud Drift", NULL, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(lab, &sub_lab, "Hardware protocol lab commands", NULL);
