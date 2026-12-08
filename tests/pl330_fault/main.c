/* SPDX-License-Identifier: Apache-2.0 */
#include <zephyr/cache.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/ztest.h>

static bool inject_next_go;
static K_SEM_DEFINE(done, 0, 2);
static atomic_t callbacks;
static int last_status;
static uint32_t last_channel;

void pl330_test_write(uint32_t value, mm_reg_t addr)
{
	/* Only substitute the first DMAGO program address. QEMU executes
	 * the undefined opcode, raises the abort IRQ and handles DMAKILL.
	 */
	static uint8_t __aligned(32) invalid_program[32] = {0xff};

	if (inject_next_go && (addr & 0xfffU) == 0xd0c) {
		inject_next_go = false;
		sys_cache_data_flush_range(invalid_program, sizeof(invalid_program));
		value = (uintptr_t)invalid_program;
	}
	sys_write32(value, addr);
}

static void completed(const struct device *dev, void *arg, uint32_t ch, int status)
{
	last_status = status;
	last_channel = ch;
	atomic_inc(&callbacks);
	k_sem_give(&done);
}

ZTEST(pl330_fault, test_reuse_after_channel_fault)
{
	static uint8_t __aligned(32) src[128], dst[128];
	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(dmac_s));
	const uint32_t ch = 1U;
	struct dma_block_config block = {
		.source_address = (uintptr_t)src, .dest_address = (uintptr_t)dst,
		.block_size = sizeof(src),
	};
	struct dma_config config = {
		.channel_direction = MEMORY_TO_MEMORY, .block_count = 1, .head_block = &block,
		.dma_callback = completed,
	};
	struct dma_status stat;

	for (size_t i = 0; i < sizeof(src); i++) {
		src[i] = i + 1U;
	}
	zassert_true(device_is_ready(dev));
	zassert_ok(dma_config(dev, ch, &config));
	inject_next_go = true;
	zassert_ok(dma_start(dev, ch));
	zassert_ok(k_sem_take(&done, K_SECONDS(1)));
	zassert_equal(last_channel, ch);
	zassert_equal(last_status, -EIO);
	zassert_equal(atomic_get(&callbacks), 1);
	zassert_ok(dma_get_status(dev, ch, &stat));
	zassert_false(stat.busy);
	zassert_equal(stat.total_copied, 0U);
	for (size_t i = 0; i < sizeof(dst); i++) {
		zassert_equal(dst[i], 0U);
	}

	zassert_ok(dma_start(dev, ch));
	zassert_ok(k_sem_take(&done, K_SECONDS(1)));
	zassert_equal(last_channel, ch);
	zassert_ok(last_status);
	zassert_equal(atomic_get(&callbacks), 2);
	zassert_mem_equal(dst, src, sizeof(src));
	zassert_ok(dma_get_status(dev, ch, &stat));
	zassert_false(stat.busy);
	zassert_equal(stat.total_copied, sizeof(src));
}

ZTEST_SUITE(pl330_fault, NULL, NULL, NULL, NULL, NULL);
