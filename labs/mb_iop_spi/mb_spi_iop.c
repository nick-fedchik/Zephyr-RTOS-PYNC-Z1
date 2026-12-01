#include <stdint.h>

#define GPIO_DATA   (*(volatile uint32_t *)0x40000000)
#define GPIO_TRI    (*(volatile uint32_t *)0x40000004)
#define TMR_TCSR0   (*(volatile uint32_t *)0x41C00000)
#define TMR_TLR0    (*(volatile uint32_t *)0x41C00004)
#define TMR_TCR0    (*(volatile uint32_t *)0x41C00008)
#define IO_SW_BASE  ((volatile uint32_t *)0x44A20000)

/*
 * SPI Pin mapping (PMOD JA <-> PMOD JB, Push-Pull):
 *   Bit 0 (JA1 / JB1): SCLK (Master out, Slave in)
 *   Bit 1 (JA2 / JB2): MOSI (Master out, Slave in)
 *   Bit 2 (JA3 / JB3): MISO (Master in, Slave out)
 *   Bit 3 (JA4 / JB4): CS   (Master out active LOW, Slave in)
 */
#define BIT_SCLK    (1u << 0)
#define BIT_MOSI    (1u << 1)
#define BIT_MISO    (1u << 2)
#define BIT_CS      (1u << 3)

#define CMD_IDLE        0
#define CMD_MASTER_XFER 1
#define CMD_SLAVE_RUN   2

struct spi_mailbox {
    volatile uint32_t cmd;          /* 0x2000 */
    volatile uint32_t status;       /* 0x2004: 0=idle, 1=busy, 2=done */
    volatile uint32_t half_cyc;     /* 0x2008: 100M/(2*hc) -> 50 = 1 MHz, 25 = 2 MHz */
    volatile uint32_t len;          /* 0x200C: bytes to transfer (<= 64) */
    volatile uint8_t  tx_buf[64];   /* 0x2010 */
    volatile uint8_t  rx_buf[64];   /* 0x2050 */
};

#define MB ((struct spi_mailbox *)0x00002000)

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

static void init_hw(void)
{
    for (int i = 0; i < 9; i++) {
        IO_SW_BASE[i] = 0;
    }
    /* Default all inputs until role is selected */
    GPIO_DATA = BIT_CS;
    GPIO_TRI  = 0xFFu;

    TMR_TLR0 = 0;
    TMR_TCSR0 = (1u << 5);
    TMR_TCSR0 = (1u << 7) | (1u << 4);
}

static void do_master_xfer(void)
{
    uint32_t hc = MB->half_cyc;
    uint32_t n = MB->len;
    if (n > 64u) n = 64u;

    /* Master outputs: SCLK, MOSI, CS. Input: MISO */
    GPIO_DATA = BIT_CS; /* CS=1, SCLK=0, MOSI=0 */
    GPIO_TRI  = (0xFFu & ~(BIT_SCLK | BIT_MOSI | BIT_CS));
    delay_cyc(hc * 4u);

    /* Assert CS=0 */
    GPIO_DATA = 0;
    delay_cyc(hc * 2u);

    for (uint32_t i = 0; i < n; i++) {
        uint8_t tx = MB->tx_buf[i];
        uint8_t rx = 0;
        for (int bit = 7; bit >= 0; bit--) {
            uint32_t mosi = ((tx >> bit) & 1u) ? BIT_MOSI : 0u;
            /* Mode 0 (CPOL=0, CPHA=0): setup MOSI while SCLK=0 */
            GPIO_DATA = mosi;
            delay_cyc(hc);
            /* Rising edge: Slave samples MOSI, Master samples MISO */
            GPIO_DATA = BIT_SCLK | mosi;
            if (GPIO_DATA & BIT_MISO) {
                rx |= (1u << bit);
            }
            delay_cyc(hc);
            /* Falling edge: SCLK=0 */
            GPIO_DATA = mosi;
        }
        MB->rx_buf[i] = rx;
        delay_cyc(hc);
    }

    delay_cyc(hc * 2u);
    GPIO_DATA = BIT_CS; /* Deassert CS=1 */
    delay_cyc(hc * 2u);
}

static void do_slave_run(void)
{
    uint32_t n = MB->len;
    if (n > 64u) n = 64u;

    /* Slave output: MISO. Inputs: SCLK, MOSI, CS */
    GPIO_DATA = 0;
    GPIO_TRI  = (0xFFu & ~BIT_MISO);

    uint32_t t0 = now_cycles();
    /* Wait for CS falling edge (CS=0) */
    while (GPIO_DATA & BIT_CS) {
        if ((uint32_t)(now_cycles() - t0) > 200000000u) {
            GPIO_TRI = 0xFFu;
            return;
        }
    }

    for (uint32_t i = 0; i < n; i++) {
        uint8_t tx = MB->tx_buf[i];
        uint8_t rx = 0;
        for (int bit = 7; bit >= 0; bit--) {
            /* Drive MISO on SCLK=0 */
            GPIO_DATA = ((tx >> bit) & 1u) ? BIT_MISO : 0u;
            /* Wait for SCLK rising edge */
            while (!(GPIO_DATA & BIT_SCLK)) {
                if (GPIO_DATA & BIT_CS) goto done;
            }
            /* Sample MOSI on rising edge */
            if (GPIO_DATA & BIT_MOSI) {
                rx |= (1u << bit);
            }
            /* Wait for SCLK falling edge */
            while (GPIO_DATA & BIT_SCLK) {
                if (GPIO_DATA & BIT_CS) goto done;
            }
        }
        MB->rx_buf[i] = rx;
    }

done:
    /* Wait for CS=1 then tristate MISO */
    t0 = now_cycles();
    while (!(GPIO_DATA & BIT_CS)) {
        if ((uint32_t)(now_cycles() - t0) > 50000000u) break;
    }
    GPIO_TRI = 0xFFu;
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
            } else if (cmd == CMD_SLAVE_RUN) {
                do_slave_run();
            }
            MB->cmd = CMD_IDLE;
            MB->status = 2;
        }
    }
    return 0;
}
