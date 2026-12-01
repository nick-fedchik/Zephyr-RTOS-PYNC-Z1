/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 03: SPI Full-Duplex Mode 0 (SCLK, MOSI, MISO, CS)
 * Runs on PYNQ-Z1 under Zephyr RTOS using PMODA (Master) and PMODB (Slave).
 */

#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_spi_fw.h"

#define PS_GPIO_PHYS    0xE000A000U
#define PMODA_BRAM_PHYS 0x40000000U
#define PMODB_BRAM_PHYS 0x42000000U

#define GPIO_DATA_2     0x048U
#define GPIO_DIRM_2     0x284U
#define GPIO_OEN_2      0x288U

#define MB_OFFSET       0x2000U
#define CMD_IDLE        0U
#define CMD_MASTER_XFER 1U
#define CMD_SLAVE_RUN   2U

struct spi_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t half_cyc;
	volatile uint32_t len;
	volatile uint8_t tx_buf[64];
	volatile uint8_t rx_buf[64];
};

static mm_reg_t ps_gpio_base;
static mm_reg_t pmoda_base;
static mm_reg_t pmodb_base;
static bool spi_mapped;

static const struct device *const fpga_dev = DEVICE_DT_GET(DT_NODELABEL(devcfg));

static int ensure_spi_ready(const struct shell *sh)
{
	if (fpga_get_status(fpga_dev) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "PL not active. Run 'pl loadfile' first.");
		return -ENODEV;
	}
	if (!spi_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&pmoda_base, PMODA_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		device_map(&pmodb_base, PMODB_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		spi_mapped = true;
	}
	return 0;
}

static int cmd_spi_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_spi_ready(sh);
	if (err) {
		return err;
	}

	sys_write32(0x7U, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_OEN_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_DATA_2);
	k_busy_wait(100);

	for (size_t i = 0; i < ARRAY_SIZE(mb_spi_fw); i++) {
		sys_write32(mb_spi_fw[i], pmoda_base + (i * 4U));
		sys_write32(mb_spi_fw[i], pmodb_base + (i * 4U));
	}

	volatile struct spi_mailbox *mba = (volatile struct spi_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct spi_mailbox *mbb = (volatile struct spi_mailbox *)(pmodb_base + MB_OFFSET);
	mba->cmd = CMD_IDLE;
	mba->status = 0U;
	mbb->cmd = CMD_IDLE;
	mbb->status = 0U;

	sys_write32(0x0U, ps_gpio_base + GPIO_DATA_2);
	k_msleep(5);

	shell_print(sh, "IOP PMODA (SPI Master) and PMODB (SPI Slave) initialized (%u bytes fw)",
		    (unsigned)(ARRAY_SIZE(mb_spi_fw) * 4U));
	return 0;
}

static int cmd_spi_xfer(const struct shell *sh, size_t argc, char **argv)
{
	int err = ensure_spi_ready(sh);
	if (err) {
		return err;
	}

	uint32_t khz = (argc > 1) ? strtoul(argv[1], NULL, 0) : 500U;
	if (khz < 50U) khz = 50U;
	if (khz > 2000U) khz = 2000U;
	uint32_t hc = 50000U / khz; /* 100M / (2 * khz*1000) */

	volatile struct spi_mailbox *mba = (volatile struct spi_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct spi_mailbox *mbb = (volatile struct spi_mailbox *)(pmodb_base + MB_OFFSET);

	/* JEDEC-style 4-byte full-duplex exchange: Master sends 9F 00 00 00, Slave returns 00 EF 70 18 */
	const uint8_t m_tx[4] = { 0x9FU, 0x00U, 0x00U, 0x00U };
	const uint8_t s_tx[4] = { 0x00U, 0xEFU, 0x70U, 0x18U };

	for (int i = 0; i < 4; i++) {
		mba->tx_buf[i] = m_tx[i];
		mba->rx_buf[i] = 0U;
		mbb->tx_buf[i] = s_tx[i];
		mbb->rx_buf[i] = 0U;
	}

	mbb->len = 4U;
	mbb->status = 0U;
	mbb->cmd = CMD_SLAVE_RUN;
	k_msleep(1);

	mba->half_cyc = hc;
	mba->len = 4U;
	mba->status = 0U;
	mba->cmd = CMD_MASTER_XFER;

	for (int t = 0; t < 100; t++) {
		if (mba->status == 2U && mbb->status == 2U) {
			break;
		}
		k_msleep(1);
	}

	shell_print(sh, "=== LAB 03: SPI Full-Duplex Mode 0 (%u kHz) ===", khz);
	shell_print(sh, "Master TX: %02x %02x %02x %02x | Master RX (MISO): %02x %02x %02x %02x",
		    m_tx[0], m_tx[1], m_tx[2], m_tx[3],
		    mba->rx_buf[0], mba->rx_buf[1], mba->rx_buf[2], mba->rx_buf[3]);
	shell_print(sh, "Slave  TX: %02x %02x %02x %02x | Slave  RX (MOSI): %02x %02x %02x %02x",
		    s_tx[0], s_tx[1], s_tx[2], s_tx[3],
		    mbb->rx_buf[0], mbb->rx_buf[1], mbb->rx_buf[2], mbb->rx_buf[3]);

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lab_spi,
	SHELL_CMD_ARG(init, NULL, "Load PMODA/PMODB IOP SPI firmware", cmd_spi_init, 1, 0),
	SHELL_CMD_ARG(xfer, NULL, "Run 4-byte full-duplex SPI xfer [khz, default 500]", cmd_spi_xfer, 1, 1),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(spi, &sub_lab_spi, "Lab 03: SPI Full-Duplex Mode 0", NULL);
