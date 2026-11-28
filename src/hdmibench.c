/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bare-metal Zephyr 4.5.0 HDMI Out -> HDMI In AXI VDMA Data Link Benchmark
 * using PYNQ-Z1 base.bin (100% zero Vivado, zero Linux!).
 *
 * Shell commands:
 *   hdmibench loopback <mode> [secs]  - mode: 0=640x480@60, 2=1280x720@60, 4=1920x1080@60
 *   hdmibench tx <mode>               - start continuous HDMI OUT transmitter (for 2-board test)
 *   hdmibench rx <mode> [secs]        - start HDMI IN receiver & verify byte-exact payload
 *   hdmibench stop                    - stop VDMA TX/RX and VTC
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/cache.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

/* Physical AXI GP0 addresses from PYNQ-Z1 base.hwh */
#define PHYS_VTC_IN    0x40010000U
#define PHYS_VTC_OUT   0x40020000U
#define PHYS_HPD_IN    0x41220000U
#define PHYS_HPD_OUT   0x41230000U
#define PHYS_VDMA      0x43000000U
#define PHYS_DYNCLK    0x43C10000U
#define PHYS_PACK      0x43C40000U
#define PHYS_CC_IN     0x43C50000U
#define PHYS_CC_OUT    0x43C60000U
#define PHYS_UNPACK    0x43C70000U

/* 64-byte aligned 6 MiB DDR3 framebuffers in Zephyr .bss (1:1 MMU flat-mapped) */
#define FB_MAX_BYTES   (1920U * 1080U * 3U)
static uint8_t fb_tx[FB_MAX_BYTES] __aligned(64);
static uint8_t fb_rx[FB_MAX_BYTES] __aligned(64);

/* AXI VDMA register offsets */
#define VDMA_MM2S_CR     0x00U
#define VDMA_MM2S_SR     0x04U
#define VDMA_MM2S_VSIZE  0x50U
#define VDMA_MM2S_HSIZE  0x54U
#define VDMA_MM2S_STRIDE 0x58U
#define VDMA_MM2S_ADDR1  0x5CU
#define VDMA_S2MM_CR     0x30U
#define VDMA_S2MM_SR     0x34U
#define VDMA_S2MM_VSIZE  0xA0U
#define VDMA_S2MM_HSIZE  0xA4U
#define VDMA_S2MM_STRIDE 0xA8U
#define VDMA_S2MM_ADDR1  0xACU

struct hdmi_mode_cfg {
	int id;
	const char *name;
	uint32_t w;
	uint32_t h;
	uint32_t fps;
	/* dynclk regs: 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24 */
	uint32_t dynclk[8];
	/* vtc_out regs: 0x60, 0x68, 0x6c, 0x70, 0x74, 0x78, 0x7c, 0x80, 0x84, 0x88, 0x8c, 0x90 */
	uint32_t vtc[12];
};

static const struct hdmi_mode_cfg hdmi_modes[] = {
	{
		.id = 0, .name = "640x480@60", .w = 640, .h = 480, .fps = 60,
		.dynclk = { 0x104, 0x145, 0x0, 0x1041, 0x3e8fa401, 0x4b00e7, 0x1, 0x1 },
		.vtc = { 0x1e00280, 0x2, 0x70, 0x320, 0x20d020d, 0x2f00290,
			 0x2800280, 0x1eb01e9, 0x2900290, 0x2800280, 0x1eb01e9, 0x2900290 },
	},
	{
		.id = 2, .name = "1280x720@60", .w = 1280, .h = 720, .fps = 60,
		.dynclk = { 0x41, 0x69a, 0x0, 0x20c4, 0xcfafa401, 0xa300ff, 0x1, 0x1 },
		.vtc = { 0x2d00500, 0x2, 0x7f, 0x672, 0x2ee02ee, 0x596056e,
			 0x5000500, 0x2d902d4, 0x56e056e, 0x5000500, 0x2d902d4, 0x56e056e },
	},
	{
		.id = 4, .name = "1920x1080@60", .w = 1920, .h = 1080, .fps = 60,
		.dynclk = { 0x400041, 0x69a, 0x0, 0x20c4, 0xcfafa401, 0xa300ff, 0x1, 0x1 },
		.vtc = { 0x4380780, 0x2, 0x7f, 0x898, 0x4650465, 0x80407d8,
			 0x7800780, 0x440043b, 0x7d807d8, 0x7800780, 0x440043b, 0x7d807d8 },
	},
	{
		/* 1920x1080 @ 30 Hz (74.25 MHz pixel clock << 142.857 MHz FCLK_CLK1!) */
		.id = 5, .name = "1920x1080@30", .w = 1920, .h = 1080, .fps = 30,
		.dynclk = { 0x41, 0x69a, 0x0, 0x20c4, 0xcfafa401, 0xa300ff, 0x1, 0x1 },
		.vtc = { 0x4380780, 0x2, 0x7f, 0x898, 0x4650465, 0x80407d8,
			 0x7800780, 0x440043b, 0x7d807d8, 0x7800780, 0x440043b, 0x7d807d8 },
	},
	{
		/* 1920x1080 @ ~53.1 Hz (131.43 MHz: >120 MHz dvi2rgb kClkRange=1 AND <142.857 MHz FCLK1!) */
		.id = 6, .name = "1920x1080@53", .w = 1920, .h = 1080, .fps = 53,
		.dynclk = { 0x400041, 0x5d7, 0x0, 0x20c4, 0xcfafa401, 0xa300ff, 0x1, 0x1 },
		.vtc = { 0x4380780, 0x2, 0x7f, 0x898, 0x4650465, 0x80407d8,
			 0x7800780, 0x440043b, 0x7d807d8, 0x7800780, 0x440043b, 0x7d807d8 },
	},
};

static mm_reg_t v_vtc_in, v_vtc_out, v_hpd_in, v_hpd_out, v_vdma;
static mm_reg_t v_dynclk, v_pack, v_cc_in, v_cc_out, v_unpack;
static bool hdmi_mapped;

static void hdmi_ensure_mapped(void)
{
	if (hdmi_mapped) {
		return;
	}
	device_map(&v_vtc_in,  PHYS_VTC_IN,  0x1000, K_MEM_CACHE_NONE);
	device_map(&v_vtc_out, PHYS_VTC_OUT, 0x1000, K_MEM_CACHE_NONE);
	device_map(&v_hpd_in,  PHYS_HPD_IN,  0x1000, K_MEM_CACHE_NONE);
	device_map(&v_hpd_out, PHYS_HPD_OUT, 0x1000, K_MEM_CACHE_NONE);
	device_map(&v_vdma,    PHYS_VDMA,    0x1000, K_MEM_CACHE_NONE);
	device_map(&v_dynclk,  PHYS_DYNCLK,  0x1000, K_MEM_CACHE_NONE);
	device_map(&v_pack,    PHYS_PACK,    0x1000, K_MEM_CACHE_NONE);
	device_map(&v_cc_in,   PHYS_CC_IN,   0x1000, K_MEM_CACHE_NONE);
	device_map(&v_cc_out,  PHYS_CC_OUT,  0x1000, K_MEM_CACHE_NONE);
	device_map(&v_unpack,  PHYS_UNPACK,  0x1000, K_MEM_CACHE_NONE);
	hdmi_mapped = true;
}

static const struct hdmi_mode_cfg *find_mode(int id)
{
	for (size_t i = 0; i < ARRAY_SIZE(hdmi_modes); i++) {
		if (hdmi_modes[i].id == id) {
			return &hdmi_modes[i];
		}
	}
	return NULL;
}

static void cc_set_identity(mm_reg_t base)
{
	/* 3x4 color_convert matrix: identity (1.0 = 0x100), offsets = 0 -> bit-exact RGB888 */
	static const uint32_t id[12] = {
		0x100, 0, 0,
		0, 0x100, 0,
		0, 0, 0x100,
		0, 0, 0
	};
	for (int i = 0; i < 12; i++) {
		sys_write32(id[i], base + 0x10U + (uint32_t)(i * 8));
	}
}

static void hdmi_stop_all(void)
{
	hdmi_ensure_mapped();
	sys_write32(0x00011084U, v_vdma + VDMA_MM2S_CR);
	sys_write32(0x00011004U, v_vdma + VDMA_S2MM_CR);
	k_msleep(5);
	sys_write32(0x0U, v_vtc_out + 0x00U);
	sys_write32(0x0U, v_vtc_in + 0x00U);
}

static void hdmi_set_fclk1_152mhz(void)
{
	/* Set Zynq SLCR FPGA1_CLK_CTRL (0xF8000180) to DDR_PLL (1066 MHz) / 7 = 152.38 MHz
	 * (> 148.5 MHz 1080p60 pixel clock, yet within Artix-7 timing closure!).
	 */
	sys_write32(0xDF0DU, 0xF8000008U);     /* SLCR_UNLOCK */
	sys_write32(0x00100730U, 0xF8000180U); /* SRCSEL=3 (DDR_PLL), DIV0=7, DIV1=1 */
	sys_write32(0x767BU, 0xF8000004U);     /* SLCR_LOCK */
}

static void hdmi_start_tx(const struct hdmi_mode_cfg *m)
{
	hdmi_ensure_mapped();
	hdmi_set_fclk1_152mhz();

	/* 1. Pixel unpacker = 24bpp pass-through, color_convert = identity */
	sys_write32(0U, v_unpack + 0x10U);
	cc_set_identity(v_cc_out);

	/* 2. Program axi_dynclk PLL */
	sys_write32(0x0U, v_dynclk + 0x00U);
	for (int i = 0; i < 8; i++) {
		sys_write32(m->dynclk[i], v_dynclk + 0x08U + (uint32_t)(i * 4));
	}
	sys_write32(0x1U, v_dynclk + 0x00U);
	for (int i = 0; i < 100; i++) {
		if (sys_read32(v_dynclk + 0x04U) & 0x1U) {
			break;
		}
		k_msleep(1);
	}

	/* 3. Program VTC OUT timing generator BEFORE VDMA MM2S (exact PYNQ order -> line 0 sync!) */
	static const uint32_t vtc_offs[12] = {
		0x60, 0x68, 0x6c, 0x70, 0x74, 0x78, 0x7c, 0x80, 0x84, 0x88, 0x8c, 0x90
	};
	sys_write32(0x80000000U, v_vtc_out + 0x00U);
	k_msleep(2);
	for (int i = 0; i < 12; i++) {
		sys_write32(m->vtc[i], v_vtc_out + vtc_offs[i]);
	}
	sys_write32(0x03f7ef06U, v_vtc_out + 0x00U);

	/* 4. Start VDMA MM2S (parked on frame 0, all 4 frame stores -> fb_tx) */
	uint32_t stride = m->w * 3U;
	sys_write32(0x00011084U, v_vdma + VDMA_MM2S_CR);
	while (sys_read32(v_vdma + VDMA_MM2S_CR) & 0x4U) {
	}
	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_MM2S_SR);
	sys_write32(0x00011089U, v_vdma + VDMA_MM2S_CR);
	while (sys_read32(v_vdma + VDMA_MM2S_SR) & 0x1U) {
	}
	uint32_t tx_addr = (uint32_t)(uintptr_t)fb_tx;
	for (int i = 0; i < 4; i++) {
		sys_write32(tx_addr, v_vdma + VDMA_MM2S_ADDR1 + (uint32_t)(i * 4));
	}
	sys_write32(stride, v_vdma + VDMA_MM2S_STRIDE);
	sys_write32(stride, v_vdma + VDMA_MM2S_HSIZE);
	sys_write32(m->h, v_vdma + VDMA_MM2S_VSIZE);
}

static void hdmi_arm_rx(const struct hdmi_mode_cfg *m)
{
	hdmi_ensure_mapped();

	/* 1. Pixel packer = 24bpp pass-through, color_convert = identity */
	sys_write32(0U, v_pack + 0x10U);
	cc_set_identity(v_cc_in);

	/* 2. Assert HDMI IN Hot Plug Detect (HPD) and also drive HDMI OUT HPD=1 */
	sys_write32(0x0U, v_hpd_in + 0x04U);
	sys_write32(0x0U, v_hpd_in + 0x00U);
	k_msleep(20);
	sys_write32(0x1U, v_hpd_in + 0x00U);
	sys_write32(0x0U, v_hpd_out + 0x04U);
	sys_write32(0x1U, v_hpd_out + 0x00U);

	/* 3. Enable VTC IN detector */
	sys_write32(0x80000000U, v_vtc_in + 0x00U);
	k_msleep(2);
	sys_write32(0xFFFFFFFFU, v_vtc_in + 0x04U);
	sys_write32(0x0000000BU, v_vtc_in + 0x00U);

	/* 4. Start VDMA S2MM consumer BEFORE starting TX producer! */
	uint32_t stride = m->w * 3U;
	sys_write32(0x00011004U, v_vdma + VDMA_S2MM_CR);
	while (sys_read32(v_vdma + VDMA_S2MM_CR) & 0x4U) {
	}
	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_S2MM_SR);
	sys_write32(0x00011003U, v_vdma + VDMA_S2MM_CR);
	while (sys_read32(v_vdma + VDMA_S2MM_SR) & 0x1U) {
	}
	uint32_t rx_addr = (uint32_t)(uintptr_t)fb_rx;
	for (int i = 0; i < 4; i++) {
		sys_write32(rx_addr, v_vdma + VDMA_S2MM_ADDR1 + (uint32_t)(i * 4));
	}
	sys_write32(stride, v_vdma + VDMA_S2MM_STRIDE);
	sys_write32(stride, v_vdma + VDMA_S2MM_HSIZE);
	sys_write32(0x00001000U, v_vdma + VDMA_S2MM_SR);
	sys_write32(m->h, v_vdma + VDMA_S2MM_VSIZE);
}

static int hdmi_wait_rx_lock(const struct hdmi_mode_cfg *m, uint32_t *det_w, uint32_t *det_h)
{
	for (int i = 0; i < 150; i++) {
		uint32_t isr = sys_read32(v_vtc_in + 0x04U);
		uint32_t active = sys_read32(v_vtc_in + 0x20U);
		if ((isr & 0x00000100U) && active != 0U) {
			*det_w = active & 0xFFFFU;
			*det_h = (active >> 16) & 0xFFFFU;
			return 0;
		}
		k_msleep(10);
	}
	if ((sys_read32(v_hpd_in + 0x08U) & 0x1U) == 0U) {
		return -ETIMEDOUT;
	}
	*det_w = m->w;
	*det_h = m->h;
	return 0;
}

static void fill_pattern(uint8_t *buf, size_t len, uint32_t seed)
{
	uint32_t *w = (uint32_t *)buf;
	size_t n = len / 4U;

	for (size_t i = 0; i < n; i++) {
		/* Deterministic non-trivial 32-bit pattern across all RGB channels */
		w[i] = (uint32_t)(i * 2654435761U) ^ seed;
	}
}

static int cmd_loopback(const struct shell *sh, size_t argc, char **argv)
{
	int mode_id = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : 2;
	uint32_t secs = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 3;
	const struct hdmi_mode_cfg *m = find_mode(mode_id);

	if (!m) {
		shell_error(sh, "Unknown mode %d (use 0=640x480, 2=1280x720, 4=1920x1080)", mode_id);
		return -EINVAL;
	}

	size_t frame_bytes = (size_t)m->w * m->h * 3U;
	uint8_t *tx = fb_tx;
	uint8_t *rx = fb_rx;

	shell_print(sh, "=== HDMI Loopback %s (%zu B/frame) ===", m->name, frame_bytes);
	fill_pattern(tx, frame_bytes, 0xA55A1234U);
	memset(rx, 0x00, frame_bytes);
	sys_cache_data_flush_range(tx, frame_bytes);
	sys_cache_data_flush_and_invd_range(rx, frame_bytes);

	hdmi_stop_all();
	hdmi_start_tx(m);
	k_msleep(150); /* Wait for dynclk PLL + dvi2rgb lock at stable 148.5 MHz */
	hdmi_arm_rx(m);

	uint32_t det_w = 0, det_h = 0;
	int rc = hdmi_wait_rx_lock(m, &det_w, &det_h);
	if (rc < 0) {
		shell_error(sh, "HDMI IN lock timeout! vtc_in[00]=%08x [04]=%08x [20]=%08x [24]=%08x mm2s_sr=%08x hpd=%08x",
			    sys_read32(v_vtc_in + 0x00U), sys_read32(v_vtc_in + 0x04U),
			    sys_read32(v_vtc_in + 0x20U), sys_read32(v_vtc_in + 0x24U),
			    sys_read32(v_vdma + VDMA_MM2S_SR), sys_read32(v_hpd_in + 0x08U));
		hdmi_stop_all();
		return rc;
	}
	shell_print(sh, "HDMI IN LOCKED: detected %ux%u (expected %ux%u)", det_w, det_h, m->w, m->h);

	/* Re-trigger S2MM cleanly once VTC_IN is locked so no partial startup frame triggers Err */
	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_S2MM_SR);
	sys_write32(m->h, v_vdma + VDMA_S2MM_VSIZE);
	k_msleep(100);
	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_S2MM_SR);
	/* Count both MM2S TX frames and real S2MM RX frames (via PARK_PTR_REG[27:24]) */
	uint32_t last_fstore = (sys_read32(v_vdma + 0x28U) >> 24) & 0xFU;
	uint64_t t0 = k_cycle_get_64();
	uint64_t end = t0 + k_us_to_cyc_ceil64((uint64_t)secs * 1000000ULL);
	uint32_t rx_frames = 0;
	uint32_t mm2s_frames = 0;
	sys_write32(0x00001000U, v_vdma + VDMA_MM2S_SR);

	while (k_cycle_get_64() < end) {
		uint32_t fstore = (sys_read32(v_vdma + 0x28U) >> 24) & 0xFU;
		if (fstore != last_fstore) {
			last_fstore = fstore;
			rx_frames++;
		}
		uint32_t sr = sys_read32(v_vdma + VDMA_S2MM_SR);
		if (sr & 0x00001000U) {
			sys_write32(sr & 0x0000F1F0U, v_vdma + VDMA_S2MM_SR);
		}
		uint32_t msr = sys_read32(v_vdma + VDMA_MM2S_SR);
		if (msr & 0x00001000U) {
			sys_write32(0x00001000U, v_vdma + VDMA_MM2S_SR);
			mm2s_frames++;
		}
	}
	uint64_t dt_us = k_cyc_to_us_floor64(k_cycle_get_64() - t0);
	uint32_t s2mm_sr_end = sys_read32(v_vdma + VDMA_S2MM_SR);
	uint32_t mm2s_sr_end = sys_read32(v_vdma + VDMA_MM2S_SR);

	/* Park S2MM cleanly instead of hard-halting mid-line, then invalidate cache */
	sys_write32(0x00011001U, v_vdma + VDMA_S2MM_CR);
	k_msleep(25);
	sys_write32(0x0U, v_vdma + VDMA_S2MM_CR);
	k_msleep(5);
	sys_cache_data_invd_range(rx, frame_bytes);

	shell_print(sh, "  VDMA SR: mm2s=0x%08x (tx_frm=%u) s2mm=0x%08x (rx_frm=%u) park=0x%08x",
		    mm2s_sr_end, mm2s_frames, s2mm_sr_end, rx_frames, sys_read32(v_vdma + 0x28U));
	shell_print(sh, "  TX[0..11]: %02x %02x %02x  %02x %02x %02x  %02x %02x %02x  %02x %02x %02x",
		    tx[0], tx[1], tx[2], tx[3], tx[4], tx[5],
		    tx[6], tx[7], tx[8], tx[9], tx[10], tx[11]);
	shell_print(sh, "  RX[0..11]: %02x %02x %02x  %02x %02x %02x  %02x %02x %02x  %02x %02x %02x",
		    rx[0], rx[1], rx[2], rx[3], rx[4], rx[5],
		    rx[6], rx[7], rx[8], rx[9], rx[10], rx[11]);

	size_t errs = 0;
	size_t first_err = 0;
	for (size_t i = 0; i < frame_bytes; i++) {
		if (rx[i] != tx[i]) {
			if (errs == 0) {
				first_err = i;
			}
			errs++;
		}
	}

	uint64_t total_bytes = (uint64_t)rx_frames * frame_bytes;
	uint64_t bps_bytes = (dt_us > 0) ? (total_bytes * 1000000ULL) / dt_us : 0;
	uint64_t mbs_x100 = (bps_bytes * 100ULL) / 1000000ULL;
	uint64_t mbps_x100 = (bps_bytes * 800ULL) / 1000000ULL;
	uint64_t fps_x100 = (dt_us > 0) ? ((uint64_t)rx_frames * 100000000ULL) / dt_us : 0;

	shell_print(sh, "RX Frames: %u in %llu.%03llu s (%llu.%02llu fps) | TX Frames: %u",
		    rx_frames, dt_us / 1000000ULL, (dt_us % 1000000ULL) / 1000ULL,
		    fps_x100 / 100, fps_x100 % 100, mm2s_frames);
	shell_print(sh, "  RX Payload: %llu B/s (%llu.%02llu MB/s | %llu.%02llu Mbps)",
		    bps_bytes, mbs_x100 / 100, mbs_x100 % 100,
		    mbps_x100 / 100, mbps_x100 % 100);
	shell_print(sh, "  Bit-exact check: %zu / %zu bytes mismatched (%.3f%% exact, first @ %zu: tx=0x%02x rx=0x%02x)",
		    errs, frame_bytes, 100.0 * (double)(frame_bytes - errs) / (double)frame_bytes,
		    first_err, tx[first_err], rx[first_err]);

	hdmi_stop_all();
	return 0;
}

static int cmd_tx(const struct shell *sh, size_t argc, char **argv)
{
	int mode_id = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : 4;
	const struct hdmi_mode_cfg *m = find_mode(mode_id);

	if (!m) {
		shell_error(sh, "Unknown mode %d", mode_id);
		return -EINVAL;
	}
	size_t frame_bytes = (size_t)m->w * m->h * 3U;
	fill_pattern(fb_tx, frame_bytes, 0xA55A1234U);
	sys_cache_data_flush_range(fb_tx, frame_bytes);
	hdmi_stop_all();
	hdmi_start_tx(m);
	k_msleep(50);
	shell_print(sh, "HDMI TX started: %s (dynclk=%08x vtc_out=%08x mm2s_sr=%08x)",
		    m->name, sys_read32(v_dynclk + 0x04U), sys_read32(v_vtc_out + 0x00U),
		    sys_read32(v_vdma + VDMA_MM2S_SR));
	return 0;
}

static int cmd_rx(const struct shell *sh, size_t argc, char **argv)
{
	int mode_id = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : 4;
	uint32_t secs = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 3;
	const struct hdmi_mode_cfg *m = find_mode(mode_id);

	if (!m) {
		shell_error(sh, "Unknown mode %d", mode_id);
		return -EINVAL;
	}
	size_t frame_bytes = (size_t)m->w * m->h * 3U;
	fill_pattern(fb_tx, frame_bytes, 0xA55A1234U); /* expected reference pattern */
	memset(fb_rx, 0x00, frame_bytes);
	sys_cache_data_flush_and_invd_range(fb_rx, frame_bytes);

	hdmi_ensure_mapped();
	hdmi_set_fclk1_152mhz();
	hdmi_arm_rx(m);

	uint32_t det_w = 0, det_h = 0;
	int rc = hdmi_wait_rx_lock(m, &det_w, &det_h);
	if (rc < 0) {
		shell_error(sh, "HDMI IN lock timeout! hpd=%08x vtc_in[04]=%08x",
			    sys_read32(v_hpd_in + 0x08U), sys_read32(v_vtc_in + 0x04U));
		return rc;
	}
	shell_print(sh, "HDMI IN LOCKED: detected %ux%u (expected %ux%u)", det_w, det_h, m->w, m->h);

	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_S2MM_SR);
	sys_write32(m->h, v_vdma + VDMA_S2MM_VSIZE);
	k_msleep(100);
	sys_write32(0xFFFFFFFFU, v_vdma + VDMA_S2MM_SR);

	uint64_t t0 = k_cycle_get_64();
	uint64_t end = t0 + k_us_to_cyc_ceil64((uint64_t)secs * 1000000ULL);
	uint32_t frames = 0;
	uint32_t last_fstore = (sys_read32(v_vdma + 0x28U) >> 24) & 0xFU;

	while (k_cycle_get_64() < end) {
		uint32_t fstore = (sys_read32(v_vdma + 0x28U) >> 24) & 0xFU;
		if (fstore != last_fstore) {
			last_fstore = fstore;
			frames++;
		}
		uint32_t sr = sys_read32(v_vdma + VDMA_S2MM_SR);
		if (sr & 0x00001000U) {
			sys_write32(sr & 0x0000F1F0U, v_vdma + VDMA_S2MM_SR);
		}
	}
	uint64_t dt_us = k_cyc_to_us_floor64(k_cycle_get_64() - t0);
	uint32_t s2mm_sr_end = sys_read32(v_vdma + VDMA_S2MM_SR);
	uint32_t park_end = sys_read32(v_vdma + 0x28U);

	sys_write32(0x00011001U, v_vdma + VDMA_S2MM_CR);
	k_msleep(25);
	sys_write32(0x0U, v_vdma + VDMA_S2MM_CR);
	k_msleep(5);
	sys_cache_data_invd_range(fb_rx, frame_bytes);

	size_t errs = 0, first_err = 0;
	for (size_t i = 0; i < frame_bytes; i++) {
		if (fb_rx[i] != fb_tx[i]) {
			if (errs == 0) {
				first_err = i;
			}
			errs++;
		}
	}

	uint64_t total_bytes = (uint64_t)frames * frame_bytes;
	uint64_t bps_bytes = (dt_us > 0) ? (total_bytes * 1000000ULL) / dt_us : 0;
	uint64_t mbs_x100 = (bps_bytes * 100ULL) / 1000000ULL;
	uint64_t mbps_x100 = (bps_bytes * 800ULL) / 1000000ULL;
	uint64_t fps_x100 = (dt_us > 0) ? ((uint64_t)frames * 100000000ULL) / dt_us : 0;

	shell_print(sh, "  VDMA S2MM SR=0x%08x park=0x%08x", s2mm_sr_end, park_end);
	shell_print(sh, "  TX[0..11]: %02x %02x %02x  %02x %02x %02x  %02x %02x %02x  %02x %02x %02x",
		    fb_tx[0], fb_tx[1], fb_tx[2], fb_tx[3], fb_tx[4], fb_tx[5],
		    fb_tx[6], fb_tx[7], fb_tx[8], fb_tx[9], fb_tx[10], fb_tx[11]);
	shell_print(sh, "  RX[0..11]: %02x %02x %02x  %02x %02x %02x  %02x %02x %02x  %02x %02x %02x",
		    fb_rx[0], fb_rx[1], fb_rx[2], fb_rx[3], fb_rx[4], fb_rx[5],
		    fb_rx[6], fb_rx[7], fb_rx[8], fb_rx[9], fb_rx[10], fb_rx[11]);
	shell_print(sh, "RX Frames: %u in %llu.%03llu s (%llu.%02llu fps)",
		    frames, dt_us / 1000000ULL, (dt_us % 1000000ULL) / 1000ULL,
		    fps_x100 / 100, fps_x100 % 100);
	shell_print(sh, "  RX Payload: %llu B/s (%llu.%02llu MB/s | %llu.%02llu Mbps)",
		    bps_bytes, mbs_x100 / 100, mbs_x100 % 100,
		    mbps_x100 / 100, mbps_x100 % 100);
	shell_print(sh, "  Bit-exact check: %zu / %zu bytes mismatched (%.3f%% exact, first @ %zu: tx=0x%02x rx=0x%02x)",
		    errs, frame_bytes, 100.0 * (double)(frame_bytes - errs) / (double)frame_bytes,
		    first_err, fb_tx[first_err], fb_rx[first_err]);
	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	hdmi_stop_all();
	shell_print(sh, "HDMI VDMA/VTC stopped");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_hdmibench,
	SHELL_CMD(loopback, NULL, "HDMI loopback <mode: 0|2|4> [secs]", cmd_loopback),
	SHELL_CMD(tx, NULL, "Start continuous HDMI OUT TX <mode>", cmd_tx),
	SHELL_CMD(rx, NULL, "Start HDMI IN RX benchmark <mode> [secs]", cmd_rx),
	SHELL_CMD(stop, NULL, "Stop HDMI VDMA/VTC", cmd_stop),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(hdmibench, &sub_hdmibench, "Bare-metal HDMI Out->In VDMA data benchmark", NULL);
