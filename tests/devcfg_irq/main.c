/* SPDX-License-Identifier: Apache-2.0 */
#include <zephyr/device.h>
#include <zephyr/drivers/fpga.h>
#include <zephyr/drivers/interrupt_controller/gic.h>
#include <zephyr/ztest.h>

#include "model.h"

#define DEVCFG DT_NODELABEL(devcfg)
#define CTRL       0x00
#define INT_STS    0x0c
#define INT_MASK   0x10
#define STATUS     0x14
#define DEST_LEN   0x24
#define DMA_DONE   BIT(12)
#define PL_DONE    BIT(2)
#define ERROR      BIT(6)

static const struct device *const fpga = DEVICE_DT_GET(DEVCFG);
static uint32_t regs[DT_REG_SIZE(DEVCFG) / sizeof(uint32_t)];
static uint32_t dma_events;
static uint32_t status_at_dma_start;
static unsigned int irq_count;
static K_SEM_DEFINE(dma_started, 0, 1);

static void raise_if_enabled(void)
{
	if ((regs[INT_STS / 4] & ~regs[INT_MASK / 4]) != 0U) {
		arm_gic_irq_set_pending(DT_IRQN(DEVCFG));
	}
}

uint32_t devcfg_model_read(mm_reg_t addr)
{
	return regs[(addr - DT_REG_ADDR(DEVCFG)) / 4];
}

void devcfg_model_write(uint32_t value, mm_reg_t addr)
{
	size_t off = addr - DT_REG_ADDR(DEVCFG);

	if (off == INT_STS) {
		regs[off / 4] &= ~value;
		return;
	}
	regs[off / 4] = value;
	switch (off) {
	case CTRL:
		/* Empty DMA queue; INIT follows PROG_B. */
		regs[STATUS / 4] = BIT(30) | ((value & BIT(30)) != 0U ? BIT(4) : 0U);
		break;
	case DEST_LEN:
		status_at_dma_start = regs[INT_STS / 4];
		k_sem_give(&dma_started);
		break;
	case INT_MASK:
		if (k_is_in_isr()) {
			irq_count++;
		}
		if ((value & PL_DONE) == 0U && (regs[INT_STS / 4] & DMA_DONE) != 0U) {
			regs[INT_STS / 4] |= PL_DONE;
		}
		raise_if_enabled();
		break;
	}
}

/* Lower priority than the calling ztest thread on this single-core target. */
static void complete_dma(void *a, void *b, void *c)
{
	for (;;) {
		k_sem_take(&dma_started, K_FOREVER);
		regs[INT_STS / 4] |= dma_events;
		raise_if_enabled();
	}
}

K_THREAD_DEFINE(completer, 1024, complete_dma, NULL, NULL, NULL,
		K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

static int load(uint32_t events)
{
	static uint32_t __aligned(8) image[] = {0xaa995566U, 0xffffffffU};

	dma_events = events;
	irq_count = 0;
	return fpga_load(fpga, image, sizeof(image));
}

ZTEST(devcfg_irq, test_separate_dma_and_pl_interrupts)
{
	int64_t start = k_uptime_get();

	zassert_ok(load(DMA_DONE));
	zassert_true(k_uptime_get() - start < 2000, "Waiter woke only after timeout");
	zassert_equal(irq_count, 2U);
	zassert_equal(fpga_get_status(fpga), FPGA_STATUS_ACTIVE);
	zassert_ok(fpga_reset(fpga));
	zassert_equal(fpga_get_status(fpga), FPGA_STATUS_INACTIVE);
}

ZTEST(devcfg_irq, test_error_wins_over_dma_done)
{
	zassert_equal(load(DMA_DONE | ERROR), -EIO);
	zassert_equal(irq_count, 1U);
	zassert_equal(regs[INT_MASK / 4], UINT32_MAX);
	zassert_equal(fpga_get_status(fpga), FPGA_STATUS_INACTIVE);
}

ZTEST(devcfg_irq, test_timeout_then_reload)
{
	zassert_equal(load(0U), -ETIMEDOUT);
	zassert_equal(irq_count, 0U);
	zassert_equal(regs[INT_MASK / 4], UINT32_MAX);
	regs[INT_STS / 4] |= DMA_DONE;
	raise_if_enabled();

	zassert_ok(load(DMA_DONE | PL_DONE));
	zassert_equal(status_at_dma_start & (DMA_DONE | PL_DONE | ERROR), 0U,
		      "A previous transfer's sticky status survived into the reload");
	zassert_equal(irq_count, 1U);
	zassert_equal(fpga_get_status(fpga), FPGA_STATUS_ACTIVE);
}

ZTEST_SUITE(devcfg_irq, NULL, NULL, NULL, NULL, NULL);
