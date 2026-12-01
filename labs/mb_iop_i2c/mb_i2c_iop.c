#include <stdint.h>

#define GPIO_DATA   (*(volatile uint32_t *)0x40000000)
#define GPIO_TRI    (*(volatile uint32_t *)0x40000004)
#define TMR_TCSR0   (*(volatile uint32_t *)0x41C00000)
#define TMR_TLR0    (*(volatile uint32_t *)0x41C00004)
#define TMR_TCR0    (*(volatile uint32_t *)0x41C00008)
#define IO_SW_BASE  ((volatile uint32_t *)0x44A20000)

/*
 * PMOD Open-Drain bit mapping:
 *   Bit 0 (JA1 / JB1): SCL
 *   Bit 1 (JA2 / JB2): SDA
 *   Bit 4 (JB7):       MARKER (active HIGH push-pull output on Slave)
 *
 * True Open-Drain: GPIO_DATA keeps SCL=0, SDA=0.
 * GPIO_TRI bit=1 releases line (High-Z -> pulled HIGH by 4.7k);
 * GPIO_TRI bit=0 drives line LOW.
 */
#define BIT_SCL     (1u << 0)
#define BIT_SDA     (1u << 1)
#define BIT_MARKER  (1u << 4)

#define CMD_IDLE        0
#define CMD_MASTER_XFER 1
#define CMD_MASTER_REC  2
#define CMD_SLAVE_RUN   3

struct i2c_mailbox {
    volatile uint32_t cmd;          /* 0x2000 */
    volatile uint32_t status;       /* 0x2004: 0=idle, 1=busy, 2=done */
    volatile uint32_t half_cyc;     /* 0x2008: 125 for 400 kHz, 500 for 100 kHz */
    volatile uint32_t addr7;        /* 0x200C: 7-bit address (0x50) */
    volatile uint32_t data_byte;    /* 0x2010: byte to write */
    volatile uint32_t inject_lock;  /* 0x2014: 1 = slave locks SDA=0 mid-byte */
    volatile uint32_t ack_addr;     /* 0x2018: 1 = ACK received */
    volatile uint32_t ack_data;     /* 0x201C: 1 = ACK received */
    volatile uint32_t bus_busy;     /* 0x2020: 1 = SDA stuck LOW before START */
    volatile uint32_t rec_clocks;   /* 0x2024: clocks needed to clear SDA */
    volatile uint32_t rx_byte;      /* 0x2028: byte received by slave */
};

#define MB ((struct i2c_mailbox *)0x00002000)

static uint32_t tri_state = 0xFFu;

static inline uint32_t now_cycles(void)
{
    return TMR_TCR0;
}

static inline void delay_cyc(uint32_t cyc)
{
    uint32_t t0 = now_cycles();
    while ((uint32_t)(now_cycles() - t0) < cyc) {
    }
}

static inline void set_od(uint32_t scl_high, uint32_t sda_high)
{
    uint32_t t = 0xFFu & ~(BIT_MARKER); /* MARKER is push-pull output */
    if (!scl_high) t &= ~BIT_SCL;
    if (!sda_high) t &= ~BIT_SDA;
    tri_state = t;
    GPIO_TRI = t;
}

static inline void set_marker(uint32_t val)
{
    if (val) GPIO_DATA = BIT_MARKER;
    else     GPIO_DATA = 0;
}

static void init_hw(void)
{
    for (int i = 0; i < 9; i++) {
        IO_SW_BASE[i] = 0;
    }
    GPIO_DATA = 0;
    set_od(1, 1); /* Release both SCL and SDA */

    TMR_TLR0 = 0;
    TMR_TCSR0 = (1u << 5);
    TMR_TCSR0 = (1u << 7) | (1u << 4);
}

static void i2c_start(uint32_t hc)
{
    set_od(1, 1);
    delay_cyc(hc);
    set_od(1, 0); /* SDA falls while SCL=1 */
    delay_cyc(hc);
    set_od(0, 0); /* SCL falls */
    delay_cyc(hc >> 1);
}

static void i2c_stop(uint32_t hc)
{
    set_od(0, 0);
    delay_cyc(hc);
    set_od(1, 0); /* SCL rises while SDA=0 */
    delay_cyc(hc);
    set_od(1, 1); /* SDA rises while SCL=1 */
    delay_cyc(hc * 2u);
}

static uint32_t i2c_write_byte(uint8_t b, uint32_t hc)
{
    for (int i = 7; i >= 0; i--) {
        uint32_t bit = (b >> i) & 1u;
        set_od(0, bit);
        delay_cyc(hc);
        set_od(1, bit);
        delay_cyc(hc);
        set_od(0, bit);
    }
    /* Release SDA for ACK bit */
    set_od(0, 1);
    delay_cyc(hc);
    set_od(1, 1);
    delay_cyc(hc >> 1);
    uint32_t ack = ((GPIO_DATA & BIT_SDA) == 0) ? 1u : 0u;
    delay_cyc(hc >> 1);
    set_od(0, 1);
    delay_cyc(hc >> 1);
    return ack;
}

static void do_master_xfer(void)
{
    uint32_t hc = MB->half_cyc;
    if ((GPIO_DATA & BIT_SDA) == 0) {
        MB->bus_busy = 1;
        MB->ack_addr = 0;
        MB->ack_data = 0;
        return;
    }
    MB->bus_busy = 0;
    i2c_start(hc);
    MB->ack_addr = i2c_write_byte((uint8_t)(MB->addr7 << 1), hc);
    MB->ack_data = i2c_write_byte((uint8_t)MB->data_byte, hc);
    if ((GPIO_DATA & BIT_SDA) == 0) {
        /* Slave locked SDA=0 -> cannot send clean STOP */
        set_od(1, 1);
        MB->bus_busy = 1;
    } else {
        i2c_stop(hc);
    }
}

static void do_master_recover(void)
{
    uint32_t hc = MB->half_cyc;
    uint32_t clocks = 0;

    set_od(1, 1);
    if ((GPIO_DATA & BIT_SDA) != 0) {
        MB->rec_clocks = 0;
        MB->bus_busy = 0;
        return;
    }

    /* Generate up to 9 SCL pulses until SDA is released */
    for (uint32_t i = 1; i <= 9; i++) {
        set_od(0, 1);
        delay_cyc(hc);
        set_od(1, 1);
        delay_cyc(hc);
        clocks = i;
        if ((GPIO_DATA & BIT_SDA) != 0) {
            break;
        }
    }
    i2c_stop(hc);
    MB->rec_clocks = clocks;
    MB->bus_busy = ((GPIO_DATA & BIT_SDA) == 0) ? 1u : 0u;
}

static int wait_scl(uint32_t level, uint32_t timeout_cyc)
{
    uint32_t t0 = now_cycles();
    while (1) {
        uint32_t s = (GPIO_DATA & BIT_SCL) ? 1u : 0u;
        if (s == level) return 1;
        if ((uint32_t)(now_cycles() - t0) > timeout_cyc) return 0;
    }
}

static void do_slave_run(void)
{
    uint32_t my_addr = MB->addr7;
    uint32_t lock = MB->inject_lock;
    uint32_t t_arm = now_cycles();

    set_od(1, 1);
    set_marker(0);

    /* Wait for START: SDA falling while SCL=1 */
    while (1) {
        if ((GPIO_DATA & BIT_SCL) && !(GPIO_DATA & BIT_SDA)) {
            break;
        }
        if ((uint32_t)(now_cycles() - t_arm) > 200000000u) return;
    }
    wait_scl(0, 1000000u);

    /* Read 8-bit Address + R/W */
    uint8_t addr_rw = 0;
    for (int i = 7; i >= 0; i--) {
        if (!wait_scl(1, 1000000u)) goto cleanup;
        if (GPIO_DATA & BIT_SDA) addr_rw |= (1u << i);
        if (!wait_scl(0, 1000000u)) goto cleanup;
    }

    /* Send ACK if address matches */
    if ((addr_rw >> 1) == my_addr) {
        set_od(1, 0); /* Pull SDA=0 for ACK */
    }
    if (!wait_scl(1, 1000000u)) goto cleanup;
    if (!wait_scl(0, 1000000u)) goto cleanup;
    set_od(1, 1); /* Release SDA */

    /* Read 8-bit Data byte */
    uint8_t data = 0;
    for (int i = 7; i >= 0; i--) {
        if (!wait_scl(1, 1000000u)) goto cleanup;
        if (GPIO_DATA & BIT_SDA) data |= (1u << i);
        if (!wait_scl(0, 1000000u)) goto cleanup;
    }
    MB->rx_byte = data;

    if (lock) {
        /* Simulate Slave stuck holding SDA=0 (e.g. during ACK / read) */
        set_od(1, 0);
        set_marker(1);
        /* Count up to 9 recovery SCL rising edges before releasing SDA */
        uint32_t rem = 5; /* Release on 5th recovery clock */
        for (uint32_t k = 0; k < rem; k++) {
            if (!wait_scl(1, 50000000u)) break;
            if (!wait_scl(0, 50000000u)) break;
        }
        set_od(1, 1);
        set_marker(0);
        return;
    }

    /* Normal ACK on data byte */
    set_od(1, 0);
    if (!wait_scl(1, 1000000u)) goto cleanup;
    if (!wait_scl(0, 1000000u)) goto cleanup;

cleanup:
    set_od(1, 1);
    set_marker(0);
}

int main(void)
{
    init_hw();
    MB->status = 0;

    while (1) {
        uint32_t cmd = MB->cmd;
        if (cmd != CMD_IDLE) {
            MB->status = 1;
            if (cmd == CMD_MASTER_XFER) {
                do_master_xfer();
            } else if (cmd == CMD_MASTER_REC) {
                do_master_recover();
            } else if (cmd == CMD_SLAVE_RUN) {
                do_slave_run();
            }
            MB->cmd = CMD_IDLE;
            MB->status = 2;
        }
    }
    return 0;
}
