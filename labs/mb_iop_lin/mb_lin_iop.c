#include <stdint.h>

#define GPIO_DATA   (*(volatile uint32_t *)0x40000000)
#define GPIO_TRI    (*(volatile uint32_t *)0x40000004)
#define TMR_TCSR0   (*(volatile uint32_t *)0x41C00000)
#define TMR_TLR0    (*(volatile uint32_t *)0x41C00004)
#define TMR_TCR0    (*(volatile uint32_t *)0x41C00008)
#define IO_SW_BASE  ((volatile uint32_t *)0x44A20000)

/*
 * LIN 1-wire Open-Drain on JA1 (bit 0)
 * GPIO_DATA keeps bit 0 = 0; GPIO_TRI bit 0 = 1 releases (4.7k pull-up -> 3.3V),
 * GPIO_TRI bit 0 = 0 drives dominant LOW.
 */
#define BIT_LIN     (1u << 0)

#define CMD_IDLE        0
#define CMD_MASTER_POLL 1
#define CMD_SLAVE_WAIT  2

struct lin_mailbox {
    volatile uint32_t cmd;          /* 0x2000 */
    volatile uint32_t status;       /* 0x2004: 0=idle, 1=busy, 2=done */
    volatile uint32_t cyc_bit;      /* 0x2008: 5208 for 19200 baud @ 100 MHz */
    volatile uint32_t pid;          /* 0x200C: Protected ID */
    volatile uint32_t resp_len;     /* 0x2010: 4 bytes */
    volatile uint32_t cal_cyc_bit;  /* 0x2014: Slave auto-calibrated cycles/bit from Sync 0x55 */
    volatile uint32_t csum_ok;      /* 0x2018: 1 = valid checksum */
    volatile uint32_t break_us;     /* 0x201C: measured break duration */
    volatile uint8_t  data[8];      /* 0x2020 */
    volatile uint32_t rx_csum;      /* 0x2028 */
};

#define MB ((struct lin_mailbox *)0x00002000)

static inline uint32_t now_cycles(void)
{
    return TMR_TCR0;
}

static inline void wait_until(uint32_t target)
{
    while ((int32_t)(now_cycles() - target) < 0) {
    }
}

static inline void lin_drive(uint32_t high)
{
    if (high) GPIO_TRI = 0xFFu;
    else      GPIO_TRI = (0xFFu & ~BIT_LIN);
}

static inline uint32_t lin_read(void)
{
    return (GPIO_DATA & BIT_LIN) ? 1u : 0u;
}

static void init_hw(void)
{
    for (int i = 0; i < 9; i++) {
        IO_SW_BASE[i] = 0;
    }
    GPIO_DATA = 0;
    lin_drive(1);

    TMR_TLR0  = 0;
    TMR_TCSR0 = (1u << 5);
    TMR_TCSR0 = (1u << 7) | (1u << 4);
}

static void uart_tx_byte(uint8_t b, uint32_t cyc)
{
    uint32_t t = now_cycles();
    /* Start bit */
    lin_drive(0);
    t += cyc;
    wait_until(t);

    for (int i = 0; i < 8; i++) {
        lin_drive((b >> i) & 1u);
        t += cyc;
        wait_until(t);
    }

    /* Stop bit */
    lin_drive(1);
    t += cyc;
    wait_until(t);
}

static int uart_rx_byte(uint8_t *out, uint32_t cyc, uint32_t timeout_cyc)
{
    uint32_t t0 = now_cycles();
    while (lin_read()) {
        if ((uint32_t)(now_cycles() - t0) > timeout_cyc) return 0;
    }
    uint32_t t = now_cycles() + (cyc >> 1);
    wait_until(t);
    if (lin_read()) return 0;

    uint8_t val = 0;
    for (int i = 0; i < 8; i++) {
        t += cyc;
        wait_until(t);
        if (lin_read()) val |= (1u << i);
    }
    t += cyc;
    wait_until(t);
    *out = val;
    return 1;
}

static uint8_t lin_checksum(uint8_t pid, const volatile uint8_t *d, uint32_t n)
{
    uint32_t sum = pid;
    for (uint32_t i = 0; i < n; i++) {
        sum += d[i];
        if (sum >= 256u) sum -= 255u;
    }
    return (uint8_t)(~sum & 0xFFu);
}

static void do_master_poll(void)
{
    uint32_t cyc = MB->cyc_bit;
    uint8_t pid = (uint8_t)MB->pid;
    uint32_t n = MB->resp_len;
    if (n > 8u) n = 8u;

    MB->csum_ok = 0;
    MB->rx_csum = 0;
    for (uint32_t i = 0; i < n; i++) MB->data[i] = 0;

    /* 1. Break Field: 14 bit times LOW + 1 bit delimiter HIGH */
    uint32_t t = now_cycles();
    lin_drive(0);
    t += cyc * 14u;
    wait_until(t);
    lin_drive(1);
    t += cyc * 2u; /* 2 bit delimiter */
    wait_until(t);

    /* 2. Sync Field (0x55) */
    uart_tx_byte(0x55u, cyc);
    t = now_cycles() + cyc;
    wait_until(t);

    /* 3. Protected Identifier (PID) */
    uart_tx_byte(pid, cyc);

    /* 4. Release bus & receive Slave response (n bytes + Checksum) */
    lin_drive(1);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = 0;
        if (!uart_rx_byte(&b, cyc, cyc * 40u)) return;
        MB->data[i] = b;
    }
    uint8_t rx_cs = 0;
    if (!uart_rx_byte(&rx_cs, cyc, cyc * 40u)) return;
    MB->rx_csum = rx_cs;
    MB->csum_ok = (rx_cs == lin_checksum(pid, MB->data, n)) ? 1u : 0u;
}

static void do_slave_wait(void)
{
    uint32_t expected_pid = MB->pid;
    uint32_t n = MB->resp_len;
    if (n > 8u) n = 8u;

    lin_drive(1);
    MB->cal_cyc_bit = 0;
    MB->break_us = 0;
    MB->csum_ok = 0;

    /* Wait for Break LOW >= 550 us (55000 cycles @ 100 MHz) */
    uint32_t t_arm = now_cycles();
    while (1) {
        while (lin_read()) {
            if ((uint32_t)(now_cycles() - t_arm) > 300000000u) return;
        }
        uint32_t t_fall = now_cycles();
        while (!lin_read()) {
            if ((uint32_t)(now_cycles() - t_fall) > 500000u) return;
        }
        uint32_t dur = (uint32_t)(now_cycles() - t_fall);
        if (dur >= 55000u) {
            MB->break_us = dur / 100u;
            break;
        }
    }

    /* Measure Sync Field 0x55 (Start=0, b0=1, b1=0, b2=1, b3=0, b4=1, b5=0, b6=1, b7=0, Stop=1) */
    /* Falling edges at: Start(0), b1(2T), b3(4T), b5(6T), b7(8T) -> 5 falling edges = 8 bit times! */
    uint32_t t_sync0 = 0, t_sync4 = 0;
    for (int e = 0; e < 5; e++) {
        uint32_t t0 = now_cycles();
        while (lin_read()) {
            if ((uint32_t)(now_cycles() - t0) > 200000u) return;
        }
        if (e == 0) t_sync0 = now_cycles();
        if (e == 4) t_sync4 = now_cycles();
        t0 = now_cycles();
        while (!lin_read()) {
            if ((uint32_t)(now_cycles() - t0) > 200000u) return;
        }
    }

    uint32_t cyc = (uint32_t)(t_sync4 - t_sync0) / 8u;
    MB->cal_cyc_bit = cyc;

    /* Receive PID using auto-calibrated baud rate */
    uint8_t rx_pid = 0;
    if (!uart_rx_byte(&rx_pid, cyc, cyc * 20u)) return;
    if (rx_pid != (uint8_t)expected_pid) return;

    /* Small inter-byte response space (2 bit times), then transmit response */
    uint32_t t_resp = now_cycles() + cyc * 2u;
    wait_until(t_resp);

    for (uint32_t i = 0; i < n; i++) {
        uart_tx_byte(MB->data[i], cyc);
    }
    uint8_t cs = lin_checksum(rx_pid, MB->data, n);
    MB->rx_csum = cs;
    uart_tx_byte(cs, cyc);
    MB->csum_ok = 1;
}

int main(void)
{
    init_hw();
    MB->status = 0;

    while (1) {
        uint32_t cmd = MB->cmd;
        if (cmd != CMD_IDLE) {
            MB->status = 1;
            if (cmd == CMD_MASTER_POLL) {
                do_master_poll();
            } else if (cmd == CMD_SLAVE_WAIT) {
                do_slave_wait();
            }
            MB->cmd = CMD_IDLE;
            MB->status = 2;
        }
    }
    return 0;
}
