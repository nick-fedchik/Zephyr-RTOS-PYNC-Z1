/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lab 05: CAN 2.0A/B Bitwise Arbitration (ID 0x100 vs 0x101) & Fault Confinement
 * Two-board PYNQ-Z1 wired-AND (PMOD JA1 = CAN_BUS, JA2 = SYNC) at 125 kbit/s.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "mb_can_fw.h"

#define PS_GPIO_PHYS    0xE000A000U
#define PMODA_BRAM_PHYS 0x40000000U
#define EMIO_PMODA_MASK BIT(0)

#define GPIO_DATA_2 0x048U
#define GPIO_DIRM_2 0x284U
#define GPIO_OEN_2  0x288U

#define MB_OFFSET      0x2000U
#define CMD_IDLE       0U
#define CMD_ARB_MASTER 1U
#define CMD_ARB_SLAVE  2U
#define CMD_FAULT_TX   3U
#define CMD_FAULT_RX   4U

#define STATUS_IDLE    0U
#define STATUS_BUSY    1U
#define STATUS_OK      2U
#define STATUS_TIMEOUT 3U

struct can_mailbox {
	volatile uint32_t cmd;
	volatile uint32_t status;
	volatile uint32_t ack_ok;
	volatile uint32_t arb_lost;
	volatile uint32_t arb_lost_bit;
	volatile uint32_t tec;
	volatile uint32_t err_passive_at;
	volatile uint32_t bus_off_at;
	volatile uint32_t rx_id;
	volatile uint32_t rx_dlc;
	volatile uint8_t rx_data[8];
};

static mm_reg_t ps_gpio_base;
static mm_reg_t pmoda_base;
static bool can_mapped;

static void ensure_mapped(void)
{
	if (!can_mapped) {
		device_map(&ps_gpio_base, PS_GPIO_PHYS, 0x1000U, K_MEM_CACHE_NONE);
		device_map(&pmoda_base, PMODA_BRAM_PHYS, 0x10000U, K_MEM_CACHE_NONE);
		can_mapped = true;
	}
}

static void pmoda_reset(bool hold)
{
	uint32_t dirm = sys_read32(ps_gpio_base + GPIO_DIRM_2);
	uint32_t oen = sys_read32(ps_gpio_base + GPIO_OEN_2);
	uint32_t data = sys_read32(ps_gpio_base + GPIO_DATA_2);

	sys_write32(dirm | EMIO_PMODA_MASK, ps_gpio_base + GPIO_DIRM_2);
	sys_write32(oen | EMIO_PMODA_MASK, ps_gpio_base + GPIO_OEN_2);

	if (hold) {
		sys_write32(data | EMIO_PMODA_MASK, ps_gpio_base + GPIO_DATA_2);
	} else {
		sys_write32(data & ~EMIO_PMODA_MASK, ps_gpio_base + GPIO_DATA_2);
	}
}

static int cmd_can_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	const struct device *fpga = DEVICE_DT_GET(DT_NODELABEL(devcfg));
	if (!device_is_ready(fpga) || fpga_get_status(fpga) != FPGA_STATUS_ACTIVE) {
		shell_error(sh, "FPGA bitstream not loaded! Run 'pl load' first.");
		return -EIO;
	}

	ensure_mapped();
	pmoda_reset(true);
	k_msleep(2);

	volatile uint32_t *bram32 = (volatile uint32_t *)pmoda_base;
	for (size_t i = 0; i < 0x1000U; i++) {
		bram32[i] = 0U;
	}
	volatile uint8_t *bram8 = (volatile uint8_t *)pmoda_base;
	for (size_t i = 0; i < sizeof(mb_can_fw); i++) {
		bram8[i] = mb_can_fw[i];
	}

	__asm__ volatile("dsb sy" ::: "memory");
	pmoda_reset(false);
	k_msleep(5);

	shell_print(sh, "PMODA CAN 2.0A firmware loaded (%zu bytes, 125 kbit/s)", sizeof(mb_can_fw));
	return 0;
}

static int run_can_cmd(const struct shell *sh, uint32_t cmd, int timeout_ms,
		       volatile struct can_mailbox **out_mb)
{
	if (!can_mapped) {
		shell_error(sh, "Run 'can init' first.");
		return -EINVAL;
	}
	volatile struct can_mailbox *mb = (volatile struct can_mailbox *)(pmoda_base + MB_OFFSET);
	mb->status = STATUS_BUSY;
	mb->ack_ok = 0U;
	mb->arb_lost = 0U;
	mb->arb_lost_bit = 0U;
	mb->tec = 0U;
	mb->err_passive_at = 0U;
	mb->bus_off_at = 0U;
	__asm__ volatile("dsb sy" ::: "memory");
	mb->cmd = cmd;

	for (int t = 0; t < timeout_ms; t++) {
		if (mb->status != STATUS_BUSY && mb->status != STATUS_IDLE) {
			break;
		}
		k_msleep(1);
	}

	if (mb->status != STATUS_OK) {
		shell_error(sh, "CAN op failed (status=%u)", mb->status);
		return -EIO;
	}
	*out_mb = mb;
	return 0;
}

static int cmd_can_arb_tx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	volatile struct can_mailbox *mb = NULL;
	int rc = run_can_cmd(sh, CMD_ARB_MASTER, 1000, &mb);
	if (rc != 0) {
		return rc;
	}
	shell_print(sh, "=== LAB 05: CAN Arbitration TX (ID=0x100, DATA=CA FE) ===");
	shell_print(sh, "Arb Lost: %u | ACK Received: %s",
		    mb->arb_lost, mb->ack_ok ? "YES (DOMINANT 0)" : "NO");
	return 0;
}

static int cmd_can_arb_rx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "CAN Arb Contender armed (ID=0x101, DATA=DE AD), waiting SYNC...");
	volatile struct can_mailbox *mb = NULL;
	int rc = run_can_cmd(sh, CMD_ARB_SLAVE, 3500, &mb);
	if (rc != 0) {
		return rc;
	}
	shell_print(sh, "CAN Arb Contender done: Arb Lost=%u (at bit #%u, ID[0]) | ACK Sent=YES",
		    mb->arb_lost, mb->arb_lost_bit);
	return 0;
}

static int cmd_can_fault_tx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	volatile struct can_mailbox *mb = NULL;
	int rc = run_can_cmd(sh, CMD_FAULT_TX, 2000, &mb);
	if (rc != 0) {
		return rc;
	}
	shell_print(sh, "=== LAB 05: CAN Fault Confinement TX ===");
	shell_print(sh, "Final TEC: %u | Error Passive at frame #%u | Bus-Off at frame #%u",
		    mb->tec, mb->err_passive_at, mb->bus_off_at);
	return 0;
}

static int cmd_can_fault_rx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "CAN Fault Injector armed on PMOD JA1 (waiting up to 3s)...");
	volatile struct can_mailbox *mb = NULL;
	int rc = run_can_cmd(sh, CMD_FAULT_RX, 3500, &mb);
	if (rc != 0) {
		return rc;
	}
	shell_print(sh, "CAN Fault Injector done: %u collisions injected", mb->tec);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_can,
	SHELL_CMD(init, NULL, "Load PMODA CAN 2.0A firmware", cmd_can_init),
	SHELL_CMD(arb_tx, NULL, "Send ID=0x100 with SYNC pulse", cmd_can_arb_tx),
	SHELL_CMD(arb_rx, NULL, "Arm ID=0x101 contender on SYNC", cmd_can_arb_rx),
	SHELL_CMD(fault_tx, NULL, "Run TEC -> Error Passive -> Bus-Off test", cmd_can_fault_tx),
	SHELL_CMD(fault_rx, NULL, "Inject dominant collisions on CAN_BUS", cmd_can_fault_rx),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(can, &sub_can, "CAN 2.0A wired-AND arbitration & fault confinement", NULL);
