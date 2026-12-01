/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 04: LIN 2.x (19.2 kbit/s, 1-wire Open-Drain)
 * Can run across two boards: pynq1 (PMOD JA Master) <-> pynq2 (PMOD JA Slave)
 * or loopback on one board: PMOD JA (Master) <-> PMOD JB (Slave).
 */

#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_lin_fw.h"

#define PS_GPIO_PHYS    0xE000A000U
#define PMODA_BRAM_PHYS 0x40000000U
#define PMODB_BRAM_PHYS 0x42000000U

#define GPIO_DATA_2     0x048U
#define GPIO_DIRM_2     0x284U
#define GPIO_OEN_2      0x288U

#define MB_OFFSET       0x2000U
#define CMD_IDLE        0U
#define CMD_MASTER_POLL 1U
#define CMD_SLAVE_WAIT  2U

struct lin_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t cyc_bit;
	volatile uint32_t pid;
	volatile uint32_t resp_len;
	volatile uint32_t cal_cyc_bit;
	volatile uint32_t csum_ok;
	volatile uint32_t break_us;
	volatile uint8_t data[8];
	volatile uint32_t rx_csum;
};

static mm_reg_t ps_gpio_base;
static mm_reg_t pmoda_base;
static mm_reg_t pmodb_base;
static bool lin_mapped;

static const struct device *const fpga_dev = DEVICE_DT_GET(DT_NODELABEL(devcfg));

static int ensure_lin_ready(const struct shell *sh)
{
	if (fpga_get_status(fpga_dev) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "PL not active. Run 'pl loadfile' first.");
		return -ENODEV;
	}
	if (!lin_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&pmoda_base, PMODA_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		device_map(&pmodb_base, PMODB_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		lin_mapped = true;
	}
	return 0;
}

static int cmd_lin_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_lin_ready(sh);
	if (err) {
		return err;
	}

	sys_write32(0x7U, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_OEN_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_DATA_2);
	k_busy_wait(100);

	for (size_t i = 0; i < ARRAY_SIZE(mb_lin_fw); i++) {
		sys_write32(mb_lin_fw[i], pmoda_base + (i * 4U));
		sys_write32(mb_lin_fw[i], pmodb_base + (i * 4U));
	}

	volatile struct lin_mailbox *mba = (volatile struct lin_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct lin_mailbox *mbb = (volatile struct lin_mailbox *)(pmodb_base + MB_OFFSET);
	mba->cmd = CMD_IDLE;
	mba->status = 0U;
	mbb->cmd = CMD_IDLE;
	mbb->status = 0U;

	sys_write32(0x0U, ps_gpio_base + GPIO_DATA_2);
	k_msleep(5);

	shell_print(sh, "IOP LIN firmware initialized (%u bytes fw)",
		    (unsigned)(ARRAY_SIZE(mb_lin_fw) * 4U));
	return 0;
}

static uint8_t compute_pid(uint8_t id6)
{
	uint8_t b0 = (id6 >> 0) & 1U;
	uint8_t b1 = (id6 >> 1) & 1U;
	uint8_t b2 = (id6 >> 2) & 1U;
	uint8_t b3 = (id6 >> 3) & 1U;
	uint8_t b4 = (id6 >> 4) & 1U;
	uint8_t b5 = (id6 >> 5) & 1U;
	uint8_t p0 = b0 ^ b1 ^ b2 ^ b4;
	uint8_t p1 = !(b1 ^ b3 ^ b4 ^ b5);
	return (id6 & 0x3FU) | (p0 << 6) | (p1 << 7);
}

static int cmd_lin_master(const struct shell *sh, size_t argc, char **argv)
{
	int err = ensure_lin_ready(sh);
	if (err) {
		return err;
	}

	uint8_t id6 = (argc > 1) ? (uint8_t)strtoul(argv[1], NULL, 0) : 0x22U;
	uint8_t pid = compute_pid(id6);

	volatile struct lin_mailbox *mba = (volatile struct lin_mailbox *)(pmoda_base + MB_OFFSET);
	mba->cyc_bit = 5208U; /* 100 MHz / 19200 = 5208 cycles (52.08 us) */
	mba->pid = pid;
	mba->resp_len = 4U;
	mba->status = 0U;
	mba->cmd = CMD_MASTER_POLL;

	for (int t = 0; t < 100; t++) {
		if (mba->status == 2U) {
			break;
		}
		k_msleep(1);
	}

	shell_print(sh, "=== LAB 04: LIN Master Poll (19.2 kbit/s, ID=0x%02x, PID=0x%02x) ===",
		    id6, pid);
	shell_print(sh, "Slave Response: %02x %02x %02x %02x | Checksum: 0x%02x (%s)",
		    mba->data[0], mba->data[1], mba->data[2], mba->data[3],
		    mba->rx_csum, mba->csum_ok ? "VALID" : "ERR");
	return 0;
}

static int cmd_lin_slave(const struct shell *sh, size_t argc, char **argv)
{
	int err = ensure_lin_ready(sh);
	if (err) {
		return err;
	}

	uint8_t id6 = (argc > 1) ? (uint8_t)strtoul(argv[1], NULL, 0) : 0x22U;
	uint8_t pid = compute_pid(id6);

	volatile struct lin_mailbox *mbb = (volatile struct lin_mailbox *)(pmoda_base + MB_OFFSET);
	mbb->pid = pid;
	mbb->resp_len = 4U;
	mbb->data[0] = 0xCAU;
	mbb->data[1] = 0xFEU;
	mbb->data[2] = 0x20U;
	mbb->data[3] = 0x26U;
	mbb->status = 0U;
	mbb->cmd = CMD_SLAVE_WAIT;

	shell_print(sh, "LIN Slave armed on PMOD JA (ID=0x%02x, PID=0x%02x), waiting up to 3s...",
		    id6, pid);

	for (int t = 0; t < 350; t++) {
		if (mbb->status == 2U) {
			break;
		}
		k_msleep(10);
	}

	uint32_t cal_baud = (mbb->cal_cyc_bit > 0U) ? (100000000U / mbb->cal_cyc_bit) : 0U;
	shell_print(sh, "LIN Slave done: Break=%u us | Sync 0x55 cal=%u cyc (%u baud) | Csum=0x%02x (%s)",
		    mbb->break_us, mbb->cal_cyc_bit, cal_baud,
		    mbb->rx_csum, mbb->csum_ok ? "SENT" : "TIMEOUT/ERR");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lab_lin,
	SHELL_CMD_ARG(init, NULL, "Load IOP LIN firmware", cmd_lin_init, 1, 0),
	SHELL_CMD_ARG(master, NULL, "Send LIN Master Break+Sync+PID & read response [id6]", cmd_lin_master, 1, 1),
	SHELL_CMD_ARG(slave, NULL, "Arm LIN Slave on PMOD JA & auto-calibrate on 0x55 [id6]", cmd_lin_slave, 1, 1),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(lin, &sub_lab_lin, "Lab 04: LIN 2.x 1-wire 19.2 kbit/s", NULL);
