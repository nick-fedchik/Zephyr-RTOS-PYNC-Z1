/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 03b: Hardware AXI Quad SPI (6.25 MHz, Mode 0) on dedicated 6-pin SPI header
 * Two-board PYNQ-Z1 (pynq1 Master <-> pynq2 Slave) using iop_arduino (0x44A10000).
 */

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_hwspi_fw.h"

#define PS_GPIO_PHYS      0xE000A000U
#define ARDUINO_BRAM_PHYS 0x44000000U
#define EMIO_ARDUINO_MASK BIT(2)

#define GPIO_DATA_2 0x048U
#define GPIO_DIRM_2 0x284U
#define GPIO_OEN_2  0x288U

#define MB_OFFSET       0x2000U
#define CMD_IDLE        0U
#define CMD_MASTER_XFER 1U
#define CMD_SLAVE_RUN   2U

#define STATUS_IDLE    0U
#define STATUS_BUSY    1U
#define STATUS_OK      2U
#define STATUS_TIMEOUT 3U

struct hwspi_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t len;
	volatile uint32_t rx_count;
	volatile uint8_t tx_buf[16];
	volatile uint8_t rx_buf[16];
};

static mm_reg_t ps_gpio_base;
static mm_reg_t arduino_base;
static bool hwspi_mapped;

static void ensure_mapped(void)
{
	if (!hwspi_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&arduino_base, ARDUINO_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		hwspi_mapped = true;
	}
}

static void arduino_reset(bool hold)
{
	uint32_t dirm = sys_read32(ps_gpio_base + GPIO_DIRM_2);
	uint32_t oen = sys_read32(ps_gpio_base + GPIO_OEN_2);
	uint32_t data = sys_read32(ps_gpio_base + GPIO_DATA_2);

	sys_write32(dirm | EMIO_ARDUINO_MASK, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(oen | EMIO_ARDUINO_MASK, ps_gpio_base + GPIO_OEN_2);

	if (hold) {
		sys_write32(data | EMIO_ARDUINO_MASK, ps_gpio_base + GPIO_DATA_2);
	} else {
		sys_write32(data & ~EMIO_ARDUINO_MASK, ps_gpio_base + GPIO_DATA_2);
	}
}

static int cmd_hwspi_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	const struct device *fpga = DEVICE_DT_GET(DT_NODELABEL(devcfg));
	if (!device_is_ready(fpga) || fpga_get_status(fpga) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "FPGA bitstream not loaded! Run 'fpga load' first.");
		return -EIO;
	}

	ensure_mapped();
	arduino_reset(true);
	k_msleep(2);

	volatile uint32_t *bram32 = (volatile uint32_t *)arduino_base;
	for (size_t i = 0; i < 0x1000U; i++) {
		bram32[i] = 0U;
	}

	volatile uint8_t *bram8 = (volatile uint8_t *)arduino_base;
	for (size_t i = 0; i < sizeof(mb_hwspi_fw); i++) {
		bram8[i] = mb_hwspi_fw[i];
	}

	__asm__ volatile("dsb sy" ::: "memory");
	arduino_reset(false);
	k_msleep(5);

	shell_print(sh, "iop_arduino HW SPI firmware loaded (%zu bytes, 6.25 MHz Mode 0)",
		    sizeof(mb_hwspi_fw));
	return 0;
}

static int cmd_hwspi_master(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (!hwspi_mapped) {
		shell_error(sh, "Run 'hwspi init' first.");
		return -EINVAL;
	}

	volatile struct hwspi_mailbox *mb =
		(volatile struct hwspi_mailbox *)(arduino_base + MB_OFFSET);

	static const uint8_t tx[4] = {0x9FU, 0x01U, 0x02U, 0x03U};
	for (int i = 0; i < 4; i++) {
		mb->tx_buf[i] = tx[i];
		mb->rx_buf[i] = 0U;
	}
	mb->len = 4U;
	mb->rx_count = 0U;
	mb->status = STATUS_BUSY;
	__asm__ volatile("dsb sy" ::: "memory");
	mb->cmd = CMD_MASTER_XFER;

	for (int t = 0; t < 500; t++) {
		if (mb->status != STATUS_BUSY && mb->status != STATUS_IDLE) {
			break;
		}
		k_msleep(1);
	}

	if (mb->status != STATUS_OK) {
		shell_error(sh, "HW SPI Master failed (status=%u)", mb->status);
		return -EIO;
	}

	shell_print(sh, "=== LAB 03b: HW AXI Quad SPI Master (6.25 MHz, 6-pin SPI) ===");
	shell_print(sh, "MOSI (TX): %02x %02x %02x %02x", tx[0], tx[1], tx[2], tx[3]);
	shell_print(sh, "MISO (RX, %u bytes): %02x %02x %02x %02x",
		    mb->rx_count, mb->rx_buf[0], mb->rx_buf[1], mb->rx_buf[2], mb->rx_buf[3]);
	return 0;
}

static int cmd_hwspi_slave(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (!hwspi_mapped) {
		shell_error(sh, "Run 'hwspi init' first.");
		return -EINVAL;
	}

	volatile struct hwspi_mailbox *mb =
		(volatile struct hwspi_mailbox *)(arduino_base + MB_OFFSET);

	static const uint8_t resp[4] = {0xAAU, 0x55U, 0x20U, 0x26U};
	for (int i = 0; i < 4; i++) {
		mb->tx_buf[i] = resp[i];
		mb->rx_buf[i] = 0U;
	}
	mb->len = 4U;
	mb->rx_count = 0U;
	mb->status = STATUS_BUSY;
	__asm__ volatile("dsb sy" ::: "memory");
	mb->cmd = CMD_SLAVE_RUN;

	shell_print(sh, "HW SPI Slave armed on 6-pin SPI header (TX=aa 55 20 26), waiting up to 3s...");

	for (int t = 0; t < 3500; t++) {
		if (mb->status != STATUS_BUSY && mb->status != STATUS_IDLE) {
			break;
		}
		k_msleep(1);
	}

	if (mb->status == STATUS_TIMEOUT) {
		shell_error(sh, "HW SPI Slave timeout (rx_count=%u)", mb->rx_count);
		return -ETIMEDOUT;
	}

	shell_print(sh, "HW SPI Slave done (%u bytes RX): %02x %02x %02x %02x",
		    mb->rx_count, mb->rx_buf[0], mb->rx_buf[1], mb->rx_buf[2], mb->rx_buf[3]);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_hwspi,
	SHELL_CMD(init, NULL, "Load iop_arduino HW SPI firmware", cmd_hwspi_init),
	SHELL_CMD(master, NULL, "Send 4 bytes at 6.25 MHz (Master)", cmd_hwspi_master),
	SHELL_CMD(slave, NULL, "Arm HW SPI Slave and reply AA 55 20 26", cmd_hwspi_slave),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(hwspi, &sub_hwspi, "Hardware AXI Quad SPI (6-pin SPI header)", NULL);
