/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * MicroBlaze IOP firmware for iop_pmoda (PMOD JA):
 * CAN 2.0A (125 kbit/s, 800 cycles/bit @ 100 MHz) over Open-Drain wired-AND bus.
 *   JA1 (bit 0): CAN_BUS (Open-Drain: 0 = driven low, 1 = Hi-Z pulled up by 4.7k)
 *   JA2 (bit 1): SYNC    (pynq1 drives falling edge to start simultaneous SOF)
 *
 * Supports:
 *   - CMD_ARB_MASTER (pynq1, ID=0x100, DATA=CA FE, drives SYNC)
 *   - CMD_ARB_SLAVE  (pynq2, ID=0x101, DATA=DE AD, waits SYNC, loses arb & sends ACK)
 *   - CMD_FAULT_TX   (pynq1, increments TEC += 8 on Bit Error -> Error Passive -> Bus-Off)
 *   - CMD_FAULT_RX   (pynq2, injects dominant collision on data phase to trigger Bit Error)
 */

#include <stdint.h>

#define MB_ADDR   0x00002000U
#define GPIO_BASE 0x40000000U
#define TIMER_BASE 0x41C00000U
#define IOSW_BASE 0x44A20000U

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define GPIO_DATA REG32(GPIO_BASE + 0x00U)
#define GPIO_TRI  REG32(GPIO_BASE + 0x04U)

#define TCSR0 REG32(TIMER_BASE + 0x00U)
#define TLR0  REG32(TIMER_BASE + 0x04U)
#define TCR0  REG32(TIMER_BASE + 0x08U)

#define CMD_IDLE       0U
#define CMD_ARB_MASTER 1U
#define CMD_ARB_SLAVE  2U
#define CMD_FAULT_TX   3U
#define CMD_FAULT_RX   4U

#define STATUS_IDLE    0U
#define STATUS_BUSY    1U
#define STATUS_OK      2U
#define STATUS_TIMEOUT 3U

#define BIT_CYC    800U /* 125 kbit/s @ 100 MHz */
#define SAMPLE_CYC 560U /* 70% sample point */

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

static uint32_t cur_tri = 0xFFU;

static void bus_init(uint32_t sync_out)
{
	/* Configure all 8 PMOD pins as plain GPIO in io_switch */
	REG32(IOSW_BASE + 0x00U) = 0U;
	REG32(IOSW_BASE + 0x04U) = 0U;
	GPIO_DATA = sync_out ? 0x02U : 0x00U; /* JA1=0 when driven, JA2=SYNC */
	cur_tri = sync_out ? 0xFDU : 0xFFU;   /* JA1=Hi-Z (1), JA2=out(0) if master */
	GPIO_TRI = cur_tri;
}

static inline void can_drive(uint32_t bit)
{
	if (bit) {
		cur_tri |= 0x01U; /* Recessive = Hi-Z */
	} else {
		cur_tri &= ~0x01U; /* Dominant = 0 */
	}
	GPIO_TRI = cur_tri;
}

static inline uint32_t can_read(void)
{
	return GPIO_DATA & 0x01U;
}

static void timer_init(void)
{
	TCSR0 = 0U;
	TLR0 = 0U;
	TCSR0 = (1U << 5);
	TCSR0 = (1U << 7) | (1U << 4);
}

static uint16_t can_crc15(const uint8_t *raw_bits, uint32_t len)
{
	uint16_t crc = 0U;
	for (uint32_t i = 0U; i < len; i++) {
		uint16_t nxt = raw_bits[i] ^ ((crc >> 14) & 1U);
		crc = (uint16_t)((crc << 1) & 0x7FFFU);
		if (nxt) {
			crc ^= 0x4599U;
		}
	}
	return crc;
}

static uint32_t build_can_frame(uint32_t id, const uint8_t *data, uint8_t dlc,
				uint8_t *out_bits, uint32_t *out_crc_end)
{
	uint8_t raw[128];
	uint32_t r = 0U;

	raw[r++] = 0U; /* SOF */
	for (int i = 10; i >= 0; i--) {
		raw[r++] = (uint8_t)((id >> i) & 1U);
	}
	raw[r++] = 0U; /* RTR */
	raw[r++] = 0U; /* IDE */
	raw[r++] = 0U; /* r0 */
	for (int i = 3; i >= 0; i--) {
		raw[r++] = (uint8_t)((dlc >> i) & 1U);
	}
	for (uint32_t b = 0U; b < dlc; b++) {
		for (int i = 7; i >= 0; i--) {
			raw[r++] = (uint8_t)((data[b] >> i) & 1U);
		}
	}

	uint16_t crc = can_crc15(raw, r);
	for (int i = 14; i >= 0; i--) {
		raw[r++] = (uint8_t)((crc >> i) & 1U);
	}

	/* Apply CAN bit stuffing from SOF through CRC15 */
	uint32_t o = 0U;
	uint8_t prev = 2U;
	uint32_t run = 0U;
	for (uint32_t i = 0U; i < r; i++) {
		uint8_t bit = raw[i];
		out_bits[o++] = bit;
		if (bit == prev) {
			run++;
		} else {
			prev = bit;
			run = 1U;
		}
		if (run == 5U) {
			uint8_t stuff = (uint8_t)(bit ^ 1U);
			out_bits[o++] = stuff;
			prev = stuff;
			run = 1U;
		}
	}

	*out_crc_end = o;
	out_bits[o++] = 1U; /* CRC Delimiter */
	out_bits[o++] = 1U; /* ACK Slot (transmitter sends recessive 1) */
	out_bits[o++] = 1U; /* ACK Delimiter */
	for (int i = 0; i < 7; i++) {
		out_bits[o++] = 1U; /* EOF */
	}
	return o;
}

static void run_arb_master(volatile struct can_mailbox *mb)
{
	uint8_t bits[160];
	uint8_t data[2] = {0xCAU, 0xFEU};
	uint32_t crc_end = 0U;
	uint32_t total = build_can_frame(0x100U, data, 2U, bits, &crc_end);

	bus_init(1U);
	/* Hold SYNC HIGH for 2 ms so contender sees rising->falling edge */
	uint32_t t0 = TCR0;
	while ((TCR0 - t0) < 200000U) {
	}

	/* Pull SYNC low to trigger both nodes at the exact same instant */
	GPIO_DATA = 0x00U;
	uint32_t t_bit = TCR0;

	uint32_t ack_seen = 0U;
	uint32_t arb_lost = 0U;

	for (uint32_t i = 0U; i < total; i++) {
		can_drive(bits[i]);
		while ((TCR0 - t_bit) < SAMPLE_CYC) {
		}
		uint32_t sampled = can_read();
		if (i == (crc_end + 1U)) { /* ACK Slot */
			if (sampled == 0U) {
				ack_seen = 1U;
			}
		} else if (i >= 1U && i <= 12U) { /* Arbitration field */
			if (bits[i] == 1U && sampled == 0U) {
				arb_lost = 1U;
				mb->arb_lost_bit = i;
				can_drive(1U);
				break;
			}
		}
		while ((TCR0 - t_bit) < BIT_CYC) {
		}
		t_bit += BIT_CYC;
	}

	can_drive(1U);
	GPIO_DATA = 0x02U;
	mb->ack_ok = ack_seen;
	mb->arb_lost = arb_lost;
	mb->status = STATUS_OK;
}

static void run_arb_slave(volatile struct can_mailbox *mb)
{
	uint8_t bits[160];
	uint8_t data[2] = {0xDEU, 0xADU};
	uint32_t crc_end = 0U;
	uint32_t total = build_can_frame(0x101U, data, 2U, bits, &crc_end);

	/* Also know winner frame length for ACK slot timing (0x100 [CA FE] has same crc_end=55?) */
	uint8_t win_bits[160];
	uint8_t win_data[2] = {0xCAU, 0xFEU};
	uint32_t win_crc_end = 0U;
	uint32_t win_total = build_can_frame(0x100U, win_data, 2U, win_bits, &win_crc_end);

	bus_init(0U);

	/* Wait for SYNC HIGH first, then falling edge 1->0 on JA2 (bit 1) up to 3s */
	uint32_t t0 = TCR0;
	while (!(GPIO_DATA & 0x02U)) {
		if ((TCR0 - t0) > 300000000U) {
			mb->status = STATUS_TIMEOUT;
			return;
		}
	}
	while (GPIO_DATA & 0x02U) {
		if ((TCR0 - t0) > 300000000U) {
			mb->status = STATUS_TIMEOUT;
			return;
		}
	}
	uint32_t t_bit = TCR0;

	uint32_t arb_lost = 0U;
	uint32_t lost_bit = 0U;

	/* Transmit until arbitration is lost, then keep sampling winner frame until ACK slot */
	uint32_t max_i = (total > win_total) ? total : win_total;
	for (uint32_t i = 0U; i < max_i; i++) {
		if (!arb_lost) {
			can_drive(bits[i]);
		} else if (i == (win_crc_end + 1U)) {
			/* Drive dominant ACK slot */
			can_drive(0U);
		} else {
			can_drive(1U);
		}

		while ((TCR0 - t_bit) < SAMPLE_CYC) {
		}
		uint32_t sampled = can_read();

		if (!arb_lost && i >= 1U && i <= 12U) {
			if (bits[i] == 1U && sampled == 0U) {
				arb_lost = 1U;
				lost_bit = i;
				can_drive(1U);
			}
		}

		while ((TCR0 - t_bit) < BIT_CYC) {
		}
		t_bit += BIT_CYC;
		if (arb_lost && i >= win_total - 1U) {
			break;
		}
	}

	can_drive(1U);
	mb->arb_lost = arb_lost;
	mb->arb_lost_bit = lost_bit;
	mb->ack_ok = 1U;
	mb->status = STATUS_OK;
}

static void run_fault_tx(volatile struct can_mailbox *mb)
{
	uint8_t bits[160];
	uint8_t data[2] = {0xCAU, 0xFEU};
	uint32_t crc_end = 0U;
	uint32_t total = build_can_frame(0x100U, data, 2U, bits, &crc_end);

	bus_init(1U);
	uint32_t tec = 0U;
	uint32_t err_passive_at = 0U;
	uint32_t bus_off_at = 0U;
	uint32_t attempt = 0U;

	while (tec < 256U && attempt < 40U) {
		attempt++;
		/* Interframe pause */
		uint32_t tw = TCR0;
		while ((TCR0 - tw) < (12U * BIT_CYC)) {
		}

		uint32_t t_bit = TCR0;
		uint32_t bit_err = 0U;

		for (uint32_t i = 0U; i < total; i++) {
			can_drive(bits[i]);
			while ((TCR0 - t_bit) < SAMPLE_CYC) {
			}
			uint32_t sampled = can_read();
			if (i <= crc_end && bits[i] != sampled) {
				bit_err = 1U;
				break;
			}
			while ((TCR0 - t_bit) < BIT_CYC) {
			}
			t_bit += BIT_CYC;
		}

		if (bit_err) {
			/* Error Flag: 6 dominant bits if Error Active (tec <= 127), else passive */
			if (tec <= 127U) {
				for (int e = 0; e < 6; e++) {
					can_drive(0U);
					while ((TCR0 - t_bit) < BIT_CYC) {
					}
					t_bit += BIT_CYC;
				}
			}
			can_drive(1U);
			tec += 8U;
			if (err_passive_at == 0U && tec > 127U) {
				err_passive_at = attempt;
			}
			if (bus_off_at == 0U && tec >= 256U) {
				bus_off_at = attempt;
			}
		} else {
			can_drive(1U);
			break;
		}
	}

	can_drive(1U);
	mb->tec = tec;
	mb->err_passive_at = err_passive_at;
	mb->bus_off_at = bus_off_at;
	mb->status = STATUS_OK;
}

static void run_fault_rx(volatile struct can_mailbox *mb)
{
	bus_init(0U);
	uint32_t injected = 0U;
	uint32_t t_start = TCR0;

	/* Inject dominant collision whenever a frame starts (wait up to 3s) */
	while ((TCR0 - t_start) < 300000000U && injected < 35U) {
		if (can_read() == 0U) { /* SOF detected */
			uint32_t t_wait = TCR0;
			/* Wait 3 bit times into ID where TX sends recessive 1 (ID=0x100 bit 3 is 1!) */
			while ((TCR0 - t_wait) < (3U * BIT_CYC + 100U)) {
			}
			/* Pull dominant LOW for 4 bit times to force Bit Error */
			can_drive(0U);
			uint32_t t_hold = TCR0;
			while ((TCR0 - t_hold) < (4U * BIT_CYC)) {
			}
			can_drive(1U);
			injected++;
			/* Wait for error frame + IFS to settle */
			uint32_t t_settle = TCR0;
			while ((TCR0 - t_settle) < (10U * BIT_CYC)) {
			}
		}
	}

	can_drive(1U);
	mb->tec = injected;
	mb->status = STATUS_OK;
}

int main(void)
{
	volatile struct can_mailbox *mb = (volatile struct can_mailbox *)MB_ADDR;

	timer_init();
	bus_init(0U);
	mb->status = STATUS_IDLE;

	while (1) {
		uint32_t cmd = mb->cmd;
		if (cmd == CMD_ARB_MASTER) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_arb_master(mb);
		} else if (cmd == CMD_ARB_SLAVE) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_arb_slave(mb);
		} else if (cmd == CMD_FAULT_TX) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_fault_tx(mb);
		} else if (cmd == CMD_FAULT_RX) {
			mb->cmd = CMD_IDLE;
			mb->status = STATUS_BUSY;
			run_fault_rx(mb);
		}
	}
	return 0;
}
