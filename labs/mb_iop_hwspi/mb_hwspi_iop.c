/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * MicroBlaze IOP firmware for iop_arduino:
 * Hardware AXI Quad SPI (0x44A10000) wired to the dedicated 6-pin SPI header
 * on PYNQ-Z1 (MISO, 5V, SCK, MOSI, SS, GND).
 * Supports both Master (6.25 MHz) and Slave Mode 0 operation.
 */

#include <stdint.h>

#define MB_ADDR         0x00002000U
#define SPI_DIRECT_BASE 0x44A10000U
#define TIMER_BASE      0x41C00000U

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* AXI Quad SPI registers (PG153) */
#define SPI_SRR   REG32(SPI_DIRECT_BASE + 0x40U)
#define SPI_CR    REG32(SPI_DIRECT_BASE + 0x60U)
#define SPI_SR    REG32(SPI_DIRECT_BASE + 0x64U)
#define SPI_DTR   REG32(SPI_DIRECT_BASE + 0x68U)
#define SPI_DRR   REG32(SPI_DIRECT_BASE + 0x6CU)
#define SPI_SSR   REG32(SPI_DIRECT_BASE + 0x70U)

#define SPICR_LOOP       (1U << 0)
#define SPICR_SPE        (1U << 1)
#define SPICR_MASTER     (1U << 2)
#define SPICR_CPOL       (1U << 3)
#define SPICR_CPHA       (1U << 4)
#define SPICR_TXFIFO_RST (1U << 5)
#define SPICR_RXFIFO_RST (1U << 6)
#define SPICR_MANUAL_SS  (1U << 7)
#define SPICR_INHIBIT    (1U << 8)

#define SPISR_RX_EMPTY   (1U << 0)
#define SPISR_TX_EMPTY   (1U << 2)

/* AXI Timer 0 registers */
#define TCSR0 REG32(TIMER_BASE + 0x00U)
#define TLR0  REG32(TIMER_BASE + 0x04U)
#define TCR0  REG32(TIMER_BASE + 0x08U)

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

static void timer_init(void)
{
	TCSR0 = 0U;
	TLR0 = 0U;
	TCSR0 = (1U << 5); /* Load 0 */
	TCSR0 = (1U << 7) | (1U << 4); /* Enable + Auto-reload */
}

static void delay_cyc(uint32_t cyc)
{
	uint32_t start = TCR0;
	while ((TCR0 - start) < cyc) {
	}
}

static void run_master(volatile struct hwspi_mailbox *mb)
{
	uint32_t n = mb->len;
	if (n == 0U || n > 16U) {
		n = 4U;
	}

	SPI_SRR = 0x0000000AU;
	delay_cyc(100U);

	/* Reset FIFOs, Master=1, Manual SS=1, Inhibit=1, Mode 0 */
	SPI_CR = SPICR_SPE | SPICR_MASTER | SPICR_TXFIFO_RST | SPICR_RXFIFO_RST |
		 SPICR_MANUAL_SS | SPICR_INHIBIT;
	SPI_CR = SPICR_SPE | SPICR_MASTER | SPICR_MANUAL_SS | SPICR_INHIBIT;

	for (uint32_t i = 0U; i < n; i++) {
		SPI_DTR = mb->tx_buf[i];
	}

	/* Assert SS=0, clear inhibit to shift at 6.25 MHz */
	SPI_SSR = 0xFFFFFFFEU;
	SPI_CR = SPICR_SPE | SPICR_MASTER | SPICR_MANUAL_SS;

	uint32_t t0 = TCR0;
	while (!(SPI_SR & SPISR_TX_EMPTY)) {
		if ((TCR0 - t0) > 1000000U) {
			SPI_SSR = 0xFFFFFFFFU;
			mb->status = STATUS_TIMEOUT;
			return;
		}
	}

	/* Wait for last byte to finish shifting out (~160 cycles/byte @ 6.25 MHz) */
	delay_cyc(300U);
	SPI_SSR = 0xFFFFFFFFU;
	SPI_CR = SPICR_SPE | SPICR_MASTER | SPICR_MANUAL_SS | SPICR_INHIBIT;

	uint32_t rxc = 0U;
	while (!(SPI_SR & SPISR_RX_EMPTY) && rxc < 16U) {
		mb->rx_buf[rxc++] = (uint8_t)(SPI_DRR & 0xFFU);
	}
	mb->rx_count = rxc;
	mb->status = STATUS_OK;
}

static void run_slave(volatile struct hwspi_mailbox *mb)
{
	uint32_t n = mb->len;
	if (n == 0U || n > 16U) {
		n = 4U;
	}

	SPI_SRR = 0x0000000AU;
	delay_cyc(100U);

	/* Slave mode: Master=0, Mode 0 (CPOL=0, CPHA=0) */
	SPI_CR = SPICR_SPE | SPICR_TXFIFO_RST | SPICR_RXFIFO_RST;
	SPI_CR = SPICR_SPE;

	/* Pre-load TX FIFO so MISO drives valid data on first SCK edge */
	for (uint32_t i = 0U; i < n; i++) {
		SPI_DTR = mb->tx_buf[i];
	}

	uint32_t rxc = 0U;
	uint32_t t0 = TCR0;
	while (rxc < n) {
		if (!(SPI_SR & SPISR_RX_EMPTY)) {
			mb->rx_buf[rxc++] = (uint8_t)(SPI_DRR & 0xFFU);
		}
		if ((TCR0 - t0) > 300000000U) { /* 3 s timeout */
			mb->rx_count = rxc;
			mb->status = STATUS_TIMEOUT;
			return;
		}
	}

	mb->rx_count = rxc;
	mb->status = STATUS_OK;
}

int main(void)
{
	volatile struct hwspi_mailbox *mb = (volatile struct hwspi_mailbox *)MB_ADDR;

	timer_init();
	mb->status = STATUS_IDLE;

	while (1) {
		uint32_t cmd = mb->cmd;
		if (cmd == CMD_MASTER_XFER) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_master(mb);
		} else if (cmd == CMD_SLAVE_RUN) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_slave(mb);
		}
	}
	return 0;
}
