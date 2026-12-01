#include <stdint.h>

#define GPIO_DATA   (*(volatile uint32_t *)0x40000000)
#define GPIO_TRI    (*(volatile uint32_t *)0x40000004)
#define TMR_TCSR0   (*(volatile uint32_t *)0x41C00000)
#define TMR_TLR0    (*(volatile uint32_t *)0x41C00004)
#define TMR_TCR0    (*(volatile uint32_t *)0x41C00008)
#define IO_SW_BASE  ((volatile uint32_t *)0x44A20000)

/*
 * PMOD pin bit mapping (bits 0..7):
 *   Bit 0 (Pin 1): TX     (output, idle HIGH)
 *   Bit 1 (Pin 2): CTS    (input, active LOW -> 0 = clear to send, 1 = pause)
 *   Bit 2 (Pin 3): RX     (input, idle HIGH)
 *   Bit 3 (Pin 4): RTS    (output, active LOW -> 0 = ready, 1 = pause)
 *   Bit 4 (Pin 7): MARKER (output, active HIGH during CPU stall or error)
 */
#define BIT_TX      (1u << 0)
#define BIT_CTS     (1u << 1)
#define BIT_RX      (1u << 2)
#define BIT_RTS     (1u << 3)
#define BIT_MARKER  (1u << 4)

#define CMD_IDLE        0
#define CMD_TX_BURST    1
#define CMD_RX_BURST    2
#define CMD_IO_RW       3

struct mailbox {
    volatile uint32_t cmd;          /* 0x2000 */
    volatile uint32_t status;       /* 0x2004: 0=idle, 1=busy, 2=done */
    volatile uint32_t cycles_bit;   /* 0x2008: e.g. 50 for 2 Mbaud @ 100 MHz */
    volatile uint32_t count;        /* 0x200C: bytes to send or received */
    volatile uint32_t flow_ctrl;    /* 0x2010: 0=off, 1=on */
    volatile uint32_t stall_us;     /* 0x2014: simulated CPU stall in us */
    volatile uint32_t stall_at;     /* 0x2018: byte index to trigger stall */
    volatile uint32_t oe_count;     /* 0x201C: Overrun Error count */
    volatile uint32_t fe_count;     /* 0x2020: Framing Error count */
    volatile uint32_t cts_pauses;   /* 0x2024: CTS pause events */
    volatile uint32_t rw_addr;      /* 0x2028 */
    volatile uint32_t rw_val;       /* 0x202C */
    volatile uint8_t  buf[512];     /* 0x2030 */
};

#define MB ((struct mailbox *)0x00002000)

static inline uint32_t now_cycles(void)
{
    return TMR_TCR0;
}

static inline void wait_until(uint32_t target)
{
    while ((int32_t)(now_cycles() - target) < 0) {
    }
}

static void init_hw(void)
{
    /* Set io_switch to all GPIO (0) */
    for (int i = 0; i < 9; i++) {
        IO_SW_BASE[i] = 0;
    }
    /* Outputs: TX (bit 0), RTS (bit 3), MARKER (bit 4). Inputs: CTS (bit 1), RX (bit 2) */
    GPIO_DATA = BIT_TX; /* TX idle HIGH, RTS=0 (ready), MARKER=0 */
    GPIO_TRI  = BIT_CTS | BIT_RX;

    /* Start free-running 100 MHz up-counter */
    TMR_TLR0  = 0;
    TMR_TCSR0 = (1u << 5); /* LOAD0 */
    TMR_TCSR0 = (1u << 7) | (1u << 4); /* ENT0 | ARHT0 */
}

static void do_tx_burst(void)
{
    uint32_t cyc = MB->cycles_bit;
    uint32_t n = MB->count;
    uint32_t fc = MB->flow_ctrl;
    uint32_t pauses = 0;
    uint32_t out = BIT_TX;

    GPIO_DATA = out;
    uint32_t t = now_cycles() + 1000; /* 10 us pre-idle */
    wait_until(t);

    for (uint32_t i = 0; i < n; i++) {
        if (fc) {
            uint32_t waited = 0;
            while (GPIO_DATA & BIT_CTS) {
                if (!waited) {
                    pauses++;
                    waited = 1;
                }
                if ((int32_t)(now_cycles() - t) > 5000000) break; /* 50 ms safety */
            }
            if (waited) {
                t = now_cycles();
            }
        }

        uint8_t b = MB->buf[i];
        /* Start bit (0) */
        GPIO_DATA = (out & ~BIT_TX);
        t += cyc;
        wait_until(t);

        /* 8 data bits LSB first */
        for (int bit = 0; bit < 8; bit++) {
            if ((b >> bit) & 1u) {
                GPIO_DATA = (out | BIT_TX);
            } else {
                GPIO_DATA = (out & ~BIT_TX);
            }
            t += cyc;
            wait_until(t);
        }

        /* Stop bit (1) */
        GPIO_DATA = (out | BIT_TX);
        t += cyc;
        wait_until(t);
    }

    MB->cts_pauses = pauses;
}

static void do_rx_burst(void)
{
    /* Wait for start bit (RX falling edge) with 2 s timeout */
    uint32_t cyc = MB->cycles_bit;
    uint32_t half = cyc >> 1;
    uint32_t fc = MB->flow_ctrl;
    uint32_t stall_cycles = MB->stall_us * 100u;
    uint32_t stall_at = MB->stall_at;
    uint32_t rx_count = 0;
    uint32_t oe = 0;
    uint32_t fe = 0;
    uint32_t rts_high = 0;
    uint32_t t_start = now_cycles();

    /* Software 64-byte FIFO simulation with hardware-exact timing */
    uint32_t fifo_level = 0;
    uint32_t stalled = 0;
    uint32_t stall_end = 0;

    GPIO_DATA = BIT_TX; /* RTS = 0 (ready) */

    while (rx_count < 512) {
        /* Wait for falling edge on RX */
        uint32_t idle_limit = (rx_count == 0) ? 200000000u :
                              (stalled ? (stall_cycles + cyc * 40u) : (cyc * 40u));
        uint32_t t_wait = now_cycles();
        while (GPIO_DATA & BIT_RX) {
            if (stalled && (int32_t)(now_cycles() - stall_end) >= 0) {
                stalled = 0;
                fifo_level = 0; /* CPU drains FIFO */
                GPIO_DATA = BIT_TX; /* MARKER=0, RTS=0 */
                rts_high = 0;
            }
            if ((uint32_t)(now_cycles() - t_wait) > idle_limit) {
                goto done;
            }
        }

        uint32_t t = now_cycles() + half;
        wait_until(t);
        if (GPIO_DATA & BIT_RX) {
            continue; /* false glitch */
        }

        uint8_t val = 0;
        for (int bit = 0; bit < 8; bit++) {
            t += cyc;
            wait_until(t);
            if (GPIO_DATA & BIT_RX) {
                val |= (1u << bit);
            }
        }

        /* Sample stop bit */
        t += cyc;
        wait_until(t);
        if (!(GPIO_DATA & BIT_RX)) {
            fe++;
        }

        /* Check CPU stall simulation */
        if (!stalled && stall_cycles > 0 && rx_count >= stall_at) {
            stalled = 1;
            stall_end = now_cycles() + stall_cycles;
            GPIO_DATA = BIT_TX | BIT_MARKER | (rts_high ? BIT_RTS : 0);
        }

        if (stalled) {
            if ((int32_t)(now_cycles() - stall_end) >= 0) {
                stalled = 0;
                fifo_level = 0;
                GPIO_DATA = BIT_TX;
                rts_high = 0;
                MB->buf[rx_count++] = val;
            } else {
                if (fifo_level < 64) {
                    fifo_level++;
                    MB->buf[rx_count++] = val;
                    if (fc && fifo_level >= 48 && !rts_high) {
                        rts_high = 1;
                        GPIO_DATA = BIT_TX | BIT_MARKER | BIT_RTS;
                    }
                } else {
                    oe++;
                }
            }
        } else {
            MB->buf[rx_count++] = val;
        }
    }

done:
    GPIO_DATA = BIT_TX;
    MB->count = rx_count;
    MB->oe_count = oe;
    MB->fe_count = fe;
    MB->cts_pauses = (uint32_t)(now_cycles() - t_start);
}

int main(void)
{
    init_hw();
    MB->status = 0;

    while (1) {
        uint32_t cmd = MB->cmd;
        if (cmd != CMD_IDLE) {
            MB->status = 1;
            if (cmd == CMD_TX_BURST) {
                do_tx_burst();
            } else if (cmd == CMD_RX_BURST) {
                do_rx_burst();
            } else if (cmd == CMD_IO_RW) {
                uint32_t a = MB->rw_addr;
                if (MB->flow_ctrl) {
                    *(volatile uint32_t *)a = MB->rw_val;
                } else {
                    MB->rw_val = *(volatile uint32_t *)a;
                }
            }
            MB->cmd = CMD_IDLE;
            MB->status = 2;
        }
    }
    return 0;
}
