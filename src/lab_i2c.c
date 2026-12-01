/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 02: I2C Open-Drain (100/400 kHz), Slave SDA Lockup & 9-Clock Bus Recovery
 * Runs on PYNQ-Z1 under Zephyr RTOS using PMODA (Master) and PMODB (Slave).
 */

#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_i2c_fw.h"

#define PS_GPIO_PHYS    0xE000A000U
#define PMODA_BRAM_PHYS 0x40000000U
#define PMODB_BRAM_PHYS 0x42000000U

#define GPIO_DATA_2     0x048U
#define GPIO_DIRM_2     0x284U
#define GPIO_OEN_2      0x288U

#define MB_OFFSET       0x2000U
#define CMD_IDLE        0U
#define CMD_MASTER_XFER 1U
#define CMD_MASTER_REC  2U
#define CMD_SLAVE_RUN   3U

struct i2c_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t half_cyc;
	volatile uint32_t addr7;
	volatile uint32_t data_byte;
	volatile uint32_t inject_lock;
	volatile uint32_t ack_addr;
	volatile uint32_t ack_data;
	volatile uint32_t bus_busy;
	volatile uint32_t rec_clocks;
	volatile uint32_t rx_byte;
};

static mm_reg_t ps_gpio_base;
static mm_reg_t pmoda_base;
static mm_reg_t pmodb_base;
static bool i2c_mapped;

static const struct device *const fpga_dev = DEVICE_DT_GET(DT_NODELABEL(devcfg));

static int ensure_i2c_ready(const struct shell *sh)
{
	if (fpga_get_status(fpga_dev) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "PL not active. Run 'pl loadfile' first.");
		return -ENODEV;
	}
	if (!i2c_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&pmoda_base, PMODA_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		device_map(&pmodb_base, PMODB_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		i2c_mapped = true;
	}
	return 0;
}

static int cmd_lab_i2c_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_i2c_ready(sh);
	if (err) {
		return err;
	}

	sys_write32(0x7U, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_OEN_2);
	sys_write32(0x7U, ps_gpio_base + GPIO_DATA_2);
	k_busy_wait(100);

	for (size_t i = 0; i < ARRAY_SIZE(mb_i2c_fw); i++) {
		sys_write32(mb_i2c_fw[i], pmoda_base + (i * 4U));
		sys_write32(mb_i2c_fw[i], pmodb_base + (i * 4U));
	}

	volatile struct i2c_mailbox *mba = (volatile struct i2c_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct i2c_mailbox *mbb = (volatile struct i2c_mailbox *)(pmodb_base + MB_OFFSET);
	mba->cmd = CMD_IDLE;
	mba->status = 0U;
	mbb->cmd = CMD_IDLE;
	mbb->status = 0U;

	sys_write32(0x0U, ps_gpio_base + GPIO_DATA_2);
	k_msleep(5);

	shell_print(sh, "IOP PMODA (I2C Master) and PMODB (I2C Slave) initialized (%u bytes fw)",
		    (unsigned)(ARRAY_SIZE(mb_i2c_fw) * 4U));
	return 0;
}

static void wait_mb(volatile struct i2c_mailbox *mb, int max_ms)
{
	for (int t = 0; t < max_ms; t++) {
		if (mb->status == 2U) {
			break;
		}
		k_msleep(1);
	}
}

static int cmd_lab_i2c_normal(const struct shell *sh, size_t argc, char **argv)
{
	int err = ensure_i2c_ready(sh);
	if (err) {
		return err;
	}

	uint32_t khz = (argc > 1) ? strtoul(argv[1], NULL, 0) : 400U;
	uint32_t hc = (khz <= 100U) ? 500U : 125U; /* 100M / (2 * hc) */

	volatile struct i2c_mailbox *mba = (volatile struct i2c_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct i2c_mailbox *mbb = (volatile struct i2c_mailbox *)(pmodb_base + MB_OFFSET);

	mbb->addr7 = 0x50U;
	mbb->inject_lock = 0U;
	mbb->rx_byte = 0U;
	mbb->status = 0U;
	mbb->cmd = CMD_SLAVE_RUN;

	k_msleep(1);

	mba->half_cyc = hc;
	mba->addr7 = 0x50U;
	mba->data_byte = 0xA5U;
	mba->status = 0U;
	mba->cmd = CMD_MASTER_XFER;

	wait_mb(mba, 100);
	wait_mb(mbb, 100);

	shell_print(sh, "=== LAB 02: I2C Normal Write (%u kHz) ===", khz);
	shell_print(sh, "Addr 0x50 ACK=%u | Data 0xA5 ACK=%u | Slave RX=0x%02x | BusBusy=%u",
		    mba->ack_addr, mba->ack_data, mbb->rx_byte, mba->bus_busy);
	return 0;
}

static int cmd_lab_i2c_lockup(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int err = ensure_i2c_ready(sh);
	if (err) {
		return err;
	}

	volatile struct i2c_mailbox *mba = (volatile struct i2c_mailbox *)(pmoda_base + MB_OFFSET);
	volatile struct i2c_mailbox *mbb = (volatile struct i2c_mailbox *)(pmodb_base + MB_OFFSET);

	/* Phase 1: Slave locks SDA=0 during 0x5A data ACK */
	mbb->addr7 = 0x50U;
	mbb->inject_lock = 1U;
	mbb->rx_byte = 0U;
	mbb->status = 0U;
	mbb->cmd = CMD_SLAVE_RUN;

	k_msleep(1);

	mba->half_cyc = 125U; /* 400 kHz */
	mba->addr7 = 0x50U;
	mba->data_byte = 0x5AU;
	mba->status = 0U;
	mba->cmd = CMD_MASTER_XFER;
	wait_mb(mba, 100);

	shell_print(sh, "=== LAB 02: I2C Bus Lockup & 9-Clock Recovery ===");
	shell_print(sh, "[Phase 1] Lockup injected: Addr ACK=%u | Data 0x5A ACK=%u | BusBusy(SDA=0)=%u",
		    mba->ack_addr, mba->ack_data, mba->bus_busy);

	/* Brief hold so stuck SDA=0 is clearly visible on LogicTracer */
	k_busy_wait(80);

	/* Phase 2: Master attempts another transfer -> detects SDA=0 Bus Busy */
	mba->status = 0U;
	mba->cmd = CMD_MASTER_XFER;
	wait_mb(mba, 50);
	shell_print(sh, "[Phase 2] Retry before recovery: BusBusy=%u (blocked)", mba->bus_busy);

	/* Phase 3: Master executes 9-clock SCL Bus Clear + STOP */
	mba->status = 0U;
	mba->cmd = CMD_MASTER_REC;
	wait_mb(mba, 100);
	wait_mb(mbb, 100);
	shell_print(sh, "[Phase 3] Bus Clear done: SCL clocks=%u | BusBusy=%u",
		    mba->rec_clocks, mba->bus_busy);

	k_busy_wait(40);

	/* Phase 4: Clean follow-up transfer proving bus is 100% recovered */
	mbb->addr7 = 0x50U;
	mbb->inject_lock = 0U;
	mbb->rx_byte = 0U;
	mbb->status = 0U;
	mbb->cmd = CMD_SLAVE_RUN;
	k_msleep(1);

	mba->addr7 = 0x50U;
	mba->data_byte = 0xA5U;
	mba->status = 0U;
	mba->cmd = CMD_MASTER_XFER;
	wait_mb(mba, 100);
	wait_mb(mbb, 100);
	shell_print(sh, "[Phase 4] Post-recovery xfer: Addr ACK=%u | Data 0xA5 ACK=%u | Slave RX=0x%02x",
		    mba->ack_addr, mba->ack_data, mbb->rx_byte);

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lab_i2c,
	SHELL_CMD_ARG(init, NULL, "Load PMODA/PMODB IOP I2C firmware", cmd_lab_i2c_init, 1, 0),
	SHELL_CMD_ARG(normal, NULL, "Normal I2C write [100|400 kHz]", cmd_lab_i2c_normal, 1, 1),
	SHELL_CMD_ARG(lockup, NULL, "Inject SDA=0 lockup & run 9-clock Bus Recovery", cmd_lab_i2c_lockup, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(i2c, &sub_lab_i2c, "Lab 02: I2C Open-Drain & Bus Recovery", NULL);
