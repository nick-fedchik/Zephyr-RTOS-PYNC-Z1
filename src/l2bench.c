/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Raw L2 Ethernet (EtherType 0x88B5) throughput & RTT benchmark for PYNQ-Z1.
 * Bypasses IP/UDP/TCP completely using Zephyr AF_PACKET (SOCK_RAW).
 *
 * Shell commands:
 *   l2bench rx sink             - count incoming 0x88B5 frames (payload B/s, Mbps, pps, loss)
 *   l2bench rx echo             - echo incoming 0x88B5 frames back to sender (RTT test)
 *   l2bench rx stop             - stop RX thread and print summary
 *   l2bench ping <mac> [n] [sz] - measure min/avg/p99/max RTT in us
 *   l2bench tx <mac> [sec] [sz] - blast raw L2 frames and report payload B/s, MB/s, Mbps, pps
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/shell/shell.h>

#define L2BENCH_ETHERTYPE 0x88B5U
#define L2BENCH_MAGIC     0x4C324231U /* "L2B1" */
#define L2BENCH_MAX_FRAME 1514U
#define L2BENCH_HDR_LEN   (sizeof(struct net_eth_hdr) + sizeof(struct l2bench_hdr))

typedef void (*eth_xlnx_gem_fast_rx_cb_t)(const struct device *dev,
					  const uint8_t *frame, uint16_t len);
extern void eth_xlnx_gem_set_fast_rx(eth_xlnx_gem_fast_rx_cb_t cb);
extern int eth_xlnx_gem_fast_tx(const struct device *dev, const void *frame, uint16_t len);

struct l2bench_hdr {
	uint32_t magic;
	uint32_t seq;
	uint32_t payload_len;
	uint32_t flags; /* 1=echo_req, 2=echo_rep, 0=stream */
} __packed;

enum rx_mode {
	RX_OFF = 0,
	RX_SINK = 1,
	RX_ECHO = 2,
};

static volatile enum rx_mode cur_rx_mode = RX_OFF;
static int rx_sock = -1;
static struct k_thread rx_thread_data;
static K_THREAD_STACK_DEFINE(rx_stack, 4096);
static k_tid_t rx_tid;

static volatile uint64_t rx_pkts;
static volatile uint64_t rx_payload_bytes;
static volatile uint64_t rx_lost;
static volatile uint32_t rx_expect_seq;
static volatile uint64_t rx_t0_cyc;
static volatile uint64_t rx_t1_cyc;

static uint8_t tx_buf[L2BENCH_MAX_FRAME];
static uint8_t rx_buf[L2BENCH_MAX_FRAME];
static uint32_t ping_rtts_us[2048];

static int parse_mac(const char *str, uint8_t mac[6])
{
	unsigned int b[6];

	if (sscanf(str, "%x:%x:%x:%x:%x:%x",
		   &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
		return -EINVAL;
	}
	for (int i = 0; i < 6; i++) {
		mac[i] = (uint8_t)(b[i] & 0xFFU);
	}
	return 0;
}

static int open_l2_socket(struct net_if **out_iface)
{
	struct net_if *iface = net_if_get_default();
	struct sockaddr_ll sll;
	int fd;

	if (!iface) {
		return -ENODEV;
	}
	fd = zsock_socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (fd < 0) {
		return -errno;
	}

	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_ifindex = net_if_get_by_iface(iface);
	sll.sll_protocol = htons(ETH_P_ALL);

	if (zsock_bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
		int err = -errno;
		zsock_close(fd);
		return err;
	}

	if (out_iface) {
		*out_iface = iface;
	}
	return fd;
}

static void rx_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	struct net_if *iface = NULL;
	int fd = open_l2_socket(&iface);
	if (fd < 0) {
		printk("l2bench rx: socket failed (%d)\n", fd);
		cur_rx_mode = RX_OFF;
		return;
	}
	rx_sock = fd;

	struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
	zsock_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	uint8_t my_mac[6];
	memcpy(my_mac, net_if_get_link_addr(iface)->addr, 6);

	while (cur_rx_mode != RX_OFF) {
		ssize_t n = zsock_recv(fd, rx_buf, sizeof(rx_buf), 0);
		if (n < (ssize_t)L2BENCH_HDR_LEN) {
			continue;
		}

		struct net_eth_hdr *eth = (struct net_eth_hdr *)rx_buf;
		if (ntohs(eth->type) != L2BENCH_ETHERTYPE) {
			continue;
		}
		struct l2bench_hdr *hdr = (struct l2bench_hdr *)(rx_buf + sizeof(*eth));
		if (hdr->magic != L2BENCH_MAGIC) {
			continue;
		}

		if (cur_rx_mode == RX_ECHO && hdr->flags == 1U) {
			struct sockaddr_ll reply_sll = { 0 };

			reply_sll.sll_family = AF_PACKET;
			reply_sll.sll_ifindex = net_if_get_by_iface(iface);
			reply_sll.sll_halen = 6;
			memcpy(reply_sll.sll_addr, eth->src.addr, 6);

			memcpy(eth->dst.addr, eth->src.addr, 6);
			memcpy(eth->src.addr, my_mac, 6);
			hdr->flags = 2U;
			(void)zsock_sendto(fd, rx_buf, (size_t)n, 0,
					   (struct sockaddr *)&reply_sll, sizeof(reply_sll));
			rx_pkts++;
			rx_payload_bytes += hdr->payload_len;
		} else if (cur_rx_mode == RX_SINK && hdr->flags == 0U) {
			uint64_t now = k_cycle_get_64();
			if (rx_pkts == 0) {
				rx_t0_cyc = now;
				rx_expect_seq = hdr->seq;
			}
			if (hdr->seq > rx_expect_seq) {
				rx_lost += (hdr->seq - rx_expect_seq);
			}
			rx_expect_seq = hdr->seq + 1U;
			rx_t1_cyc = now;
			rx_pkts++;
			rx_payload_bytes += hdr->payload_len;
		}
	}

	zsock_close(fd);
	rx_sock = -1;
}

static void print_rx_stats(const struct shell *sh)
{
	uint64_t pkts = rx_pkts;
	uint64_t bytes = rx_payload_bytes;
	uint64_t lost = rx_lost;
	uint64_t dt_us = (pkts > 1) ? k_cyc_to_us_floor64(rx_t1_cyc - rx_t0_cyc) : 0;

	if (dt_us > 0) {
		uint64_t bps_bytes = (bytes * 1000000ULL) / dt_us;
		uint64_t mbps_x100 = (bps_bytes * 800ULL) / 1000000ULL;
		uint64_t mbs_x100 = (bps_bytes * 100ULL) / 1000000ULL;
		uint64_t pps = (pkts * 1000000ULL) / dt_us;

		shell_print(sh, "RX stats: pkts=%llu lost=%llu dur=%llu.%03llu s",
			    pkts, lost, dt_us / 1000000ULL, (dt_us % 1000000ULL) / 1000ULL);
		shell_print(sh, "  Payload: %llu B/s (%llu.%02llu MB/s | %llu.%02llu Mbps) | %llu pps",
			    bps_bytes, mbs_x100 / 100, mbs_x100 % 100,
			    mbps_x100 / 100, mbps_x100 % 100, pps);
	} else {
		shell_print(sh, "RX stats: pkts=%llu payload_bytes=%llu lost=%llu",
			    pkts, bytes, lost);
	}
}

static int cmd_rx_start(const struct shell *sh, enum rx_mode mode)
{
	if (cur_rx_mode != RX_OFF) {
		cur_rx_mode = RX_OFF;
		if (rx_tid) {
			k_thread_join(&rx_thread_data, K_SECONDS(1));
		}
	}
	rx_pkts = 0;
	rx_payload_bytes = 0;
	rx_lost = 0;
	rx_t0_cyc = 0;
	rx_t1_cyc = 0;
	cur_rx_mode = mode;

	rx_tid = k_thread_create(&rx_thread_data, rx_stack, K_THREAD_STACK_SIZEOF(rx_stack),
				 rx_thread_fn, NULL, NULL, NULL,
				 K_PRIO_COOP(7), 0, K_NO_WAIT);
	shell_print(sh, "l2bench rx started (%s)", mode == RX_ECHO ? "echo" : "sink");
	return 0;
}

static int cmd_rx_sink(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	return cmd_rx_start(sh, RX_SINK);
}

static int cmd_rx_echo(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	return cmd_rx_start(sh, RX_ECHO);
}

static int cmd_rx_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (cur_rx_mode != RX_OFF) {
		cur_rx_mode = RX_OFF;
		if (rx_tid) {
			k_thread_join(&rx_thread_data, K_SECONDS(1));
			rx_tid = NULL;
		}
	}
	print_rx_stats(sh);
	return 0;
}

static int cmd_rx_stats(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	print_rx_stats(sh);
	return 0;
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t va = *(const uint32_t *)a;
	uint32_t vb = *(const uint32_t *)b;
	return (va > vb) - (va < vb);
}

static int cmd_ping(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t dst[6];
	uint32_t count = 500;
	uint32_t payload = 64;
	struct net_if *iface = NULL;

	if (argc < 2 || parse_mac(argv[1], dst) < 0) {
		shell_error(sh, "Usage: l2bench ping <dst_mac> [count] [payload_bytes]");
		return -EINVAL;
	}
	if (argc >= 3) {
		count = (uint32_t)strtoul(argv[2], NULL, 0);
	}
	if (argc >= 4) {
		payload = (uint32_t)strtoul(argv[3], NULL, 0);
	}
	if (count == 0 || count > ARRAY_SIZE(ping_rtts_us)) {
		count = ARRAY_SIZE(ping_rtts_us);
	}
	if (payload > L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN) {
		payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN;
	}

	int fd = open_l2_socket(&iface);
	if (fd < 0) {
		shell_error(sh, "open_l2_socket failed: %d", fd);
		return fd;
	}

	struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
	zsock_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	struct net_eth_hdr *eth = (struct net_eth_hdr *)tx_buf;
	struct l2bench_hdr *hdr = (struct l2bench_hdr *)(tx_buf + sizeof(*eth));
	size_t frame_len = L2BENCH_HDR_LEN + payload;
	if (frame_len < 60U) {
		frame_len = 60U;
	}

	memcpy(eth->dst.addr, dst, 6);
	memcpy(eth->src.addr, net_if_get_link_addr(iface)->addr, 6);
	eth->type = htons(L2BENCH_ETHERTYPE);
	memset(tx_buf + L2BENCH_HDR_LEN, 0xA5, frame_len - L2BENCH_HDR_LEN);

	struct sockaddr_ll dst_sll = { 0 };
	dst_sll.sll_family = AF_PACKET;
	dst_sll.sll_ifindex = net_if_get_by_iface(iface);
	dst_sll.sll_halen = 6;
	memcpy(dst_sll.sll_addr, dst, 6);

	uint32_t ok = 0;
	uint64_t sum_us = 0;

	for (uint32_t i = 0; i < count; i++) {
		hdr->magic = L2BENCH_MAGIC;
		hdr->seq = i;
		hdr->payload_len = payload;
		hdr->flags = 1U;

		uint64_t t0 = k_cycle_get_64();
		if (zsock_sendto(fd, tx_buf, frame_len, 0,
				 (struct sockaddr *)&dst_sll, sizeof(dst_sll)) < 0) {
			continue;
		}

		for (;;) {
			ssize_t n = zsock_recv(fd, rx_buf, sizeof(rx_buf), 0);
			if (n < (ssize_t)L2BENCH_HDR_LEN) {
				break;
			}
			struct l2bench_hdr *rh = (struct l2bench_hdr *)(rx_buf + sizeof(*eth));
			if (rh->magic == L2BENCH_MAGIC && rh->flags == 2U && rh->seq == i) {
				uint32_t rtt_us = (uint32_t)k_cyc_to_us_floor64(k_cycle_get_64() - t0);
				ping_rtts_us[ok++] = rtt_us;
				sum_us += rtt_us;
				break;
			}
		}
	}

	zsock_close(fd);

	if (ok == 0) {
		shell_error(sh, "No replies received (0/%u)", count);
		return -ETIMEDOUT;
	}

	qsort(ping_rtts_us, ok, sizeof(uint32_t), cmp_u32);
	uint32_t p99 = ping_rtts_us[(ok * 99U) / 100U];
	shell_print(sh, "Raw L2 ping (%u/%u ok, payload=%u B): min=%u us avg=%llu us p99=%u us max=%u us",
		    ok, count, payload, ping_rtts_us[0], sum_us / ok, p99, ping_rtts_us[ok - 1]);
	return 0;
}

static int cmd_tx(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t dst[6];
	uint32_t secs = 5;
	uint32_t payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN; /* 1484 B pure payload */
	struct net_if *iface = NULL;

	if (argc < 2 || parse_mac(argv[1], dst) < 0) {
		shell_error(sh, "Usage: l2bench tx <dst_mac> [secs] [payload_bytes]");
		return -EINVAL;
	}
	if (argc >= 3) {
		secs = (uint32_t)strtoul(argv[2], NULL, 0);
	}
	if (argc >= 4) {
		payload = (uint32_t)strtoul(argv[3], NULL, 0);
	}
	if (payload > L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN) {
		payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN;
	}

	int fd = open_l2_socket(&iface);
	if (fd < 0) {
		shell_error(sh, "open_l2_socket failed: %d", fd);
		return fd;
	}

	struct net_eth_hdr *eth = (struct net_eth_hdr *)tx_buf;
	struct l2bench_hdr *hdr = (struct l2bench_hdr *)(tx_buf + sizeof(*eth));
	size_t frame_len = L2BENCH_HDR_LEN + payload;
	if (frame_len < 60U) {
		frame_len = 60U;
	}

	memcpy(eth->dst.addr, dst, 6);
	memcpy(eth->src.addr, net_if_get_link_addr(iface)->addr, 6);
	eth->type = htons(L2BENCH_ETHERTYPE);
	memset(tx_buf + L2BENCH_HDR_LEN, 0x5A, frame_len - L2BENCH_HDR_LEN);

	struct sockaddr_ll dst_sll = { 0 };
	dst_sll.sll_family = AF_PACKET;
	dst_sll.sll_ifindex = net_if_get_by_iface(iface);
	dst_sll.sll_halen = 6;
	memcpy(dst_sll.sll_addr, dst, 6);

	uint64_t t0 = k_cycle_get_64();
	uint64_t end = t0 + k_us_to_cyc_ceil64((uint64_t)secs * 1000000ULL);
	uint64_t sent = 0;
	uint64_t errs = 0;
	uint32_t seq = 0;

	while (k_cycle_get_64() < end) {
		hdr->magic = L2BENCH_MAGIC;
		hdr->seq = seq++;
		hdr->payload_len = payload;
		hdr->flags = 0U;

		if (zsock_sendto(fd, tx_buf, frame_len, 0,
				 (struct sockaddr *)&dst_sll, sizeof(dst_sll)) < 0) {
			errs++;
		} else {
			sent++;
		}
	}

	uint64_t dt_us = k_cyc_to_us_floor64(k_cycle_get_64() - t0);
	zsock_close(fd);

	uint64_t total_payload = sent * payload;
	uint64_t bps_bytes = (dt_us > 0) ? (total_payload * 1000000ULL) / dt_us : 0;
	uint64_t mbps_x100 = (bps_bytes * 800ULL) / 1000000ULL;
	uint64_t mbs_x100 = (bps_bytes * 100ULL) / 1000000ULL;
	uint64_t pps = (dt_us > 0) ? (sent * 1000000ULL) / dt_us : 0;

	shell_print(sh, "Raw L2 TX: pkts=%llu errs=%llu payload=%u B/pkt dur=%llu.%03llu s",
		    sent, errs, payload, dt_us / 1000000ULL, (dt_us % 1000000ULL) / 1000ULL);
	shell_print(sh, "  Payload: %llu B/s (%llu.%02llu MB/s | %llu.%02llu Mbps) | %llu pps",
		    bps_bytes, mbs_x100 / 100, mbs_x100 % 100,
		    mbps_x100 / 100, mbps_x100 % 100, pps);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_rx,
	SHELL_CMD(sink, NULL, "Start RX sink (throughput)", cmd_rx_sink),
	SHELL_CMD(echo, NULL, "Start RX echo (RTT)", cmd_rx_echo),
	SHELL_CMD(stop, NULL, "Stop RX and print stats", cmd_rx_stop),
	SHELL_CMD(stats, NULL, "Print RX stats", cmd_rx_stats),
	SHELL_SUBCMD_SET_END
);

static volatile enum rx_mode zc_mode = RX_OFF;
static uint8_t zc_my_mac[6];
static uint8_t zc_echo_buf[L2BENCH_MAX_FRAME];
static volatile uint32_t zc_ping_seq;
static volatile bool zc_ping_got;

static void zc_fast_rx_cb(const struct device *dev, const uint8_t *frame, uint16_t len)
{
	if (len < L2BENCH_HDR_LEN) {
		return;
	}
	const struct net_eth_hdr *eth = (const struct net_eth_hdr *)frame;
	const struct l2bench_hdr *hdr = (const struct l2bench_hdr *)(frame + sizeof(*eth));

	if (hdr->magic != L2BENCH_MAGIC) {
		return;
	}

	if (zc_mode == RX_SINK && hdr->flags == 0U) {
		uint64_t now = k_cycle_get_64();
		if (rx_pkts == 0) {
			rx_t0_cyc = now;
			rx_expect_seq = hdr->seq;
		}
		if (hdr->seq > rx_expect_seq) {
			rx_lost += (hdr->seq - rx_expect_seq);
		}
		rx_expect_seq = hdr->seq + 1U;
		rx_t1_cyc = now;
		rx_pkts++;
		rx_payload_bytes += hdr->payload_len;
	} else if (zc_mode == RX_ECHO && hdr->flags == 1U) {
		struct net_eth_hdr *reth = (struct net_eth_hdr *)zc_echo_buf;
		struct l2bench_hdr *rhdr = (struct l2bench_hdr *)(zc_echo_buf + sizeof(*reth));
		memcpy(zc_echo_buf, frame, len);
		memcpy(reth->dst.addr, eth->src.addr, 6);
		memcpy(reth->src.addr, zc_my_mac, 6);
		rhdr->flags = 2U;
		(void)eth_xlnx_gem_fast_tx(dev, zc_echo_buf, len);
		rx_pkts++;
		rx_payload_bytes += hdr->payload_len;
	} else if (hdr->flags == 2U && hdr->seq == zc_ping_seq) {
		zc_ping_got = true;
	}
}

static int cmd_zcrx(const struct shell *sh, size_t argc, char **argv)
{
	struct net_if *iface = net_if_get_default();
	const char *m = (argc >= 2) ? argv[1] : "sink";

	if (strcmp(m, "stop") == 0) {
		eth_xlnx_gem_set_fast_rx(NULL);
		zc_mode = RX_OFF;
		print_rx_stats(sh);
		return 0;
	}
	memcpy(zc_my_mac, net_if_get_link_addr(iface)->addr, 6);
	rx_pkts = 0;
	rx_payload_bytes = 0;
	rx_lost = 0;
	rx_t0_cyc = 0;
	rx_t1_cyc = 0;
	zc_mode = (strcmp(m, "echo") == 0) ? RX_ECHO : RX_SINK;
	eth_xlnx_gem_set_fast_rx(zc_fast_rx_cb);
	shell_print(sh, "l2bench zero-copy RX started (%s)", m);
	return 0;
}

static int cmd_zcping(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t dst[6];
	uint32_t count = 1000;
	uint32_t payload = 64;
	struct net_if *iface = net_if_get_default();
	const struct device *dev = net_if_get_device(iface);

	if (argc < 2 || parse_mac(argv[1], dst) < 0) {
		shell_error(sh, "Usage: l2bench zcping <dst_mac> [count] [payload]");
		return -EINVAL;
	}
	if (argc >= 3) {
		count = (uint32_t)strtoul(argv[2], NULL, 0);
	}
	if (argc >= 4) {
		payload = (uint32_t)strtoul(argv[3], NULL, 0);
	}
	if (count == 0 || count > ARRAY_SIZE(ping_rtts_us)) {
		count = ARRAY_SIZE(ping_rtts_us);
	}
	if (payload > L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN) {
		payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN;
	}

	struct net_eth_hdr *eth = (struct net_eth_hdr *)tx_buf;
	struct l2bench_hdr *hdr = (struct l2bench_hdr *)(tx_buf + sizeof(*eth));
	uint16_t frame_len = (uint16_t)(L2BENCH_HDR_LEN + payload);
	if (frame_len < 60U) {
		frame_len = 60U;
	}
	memcpy(eth->dst.addr, dst, 6);
	memcpy(eth->src.addr, net_if_get_link_addr(iface)->addr, 6);
	eth->type = htons(L2BENCH_ETHERTYPE);
	memset(tx_buf + L2BENCH_HDR_LEN, 0xA5, frame_len - L2BENCH_HDR_LEN);

	zc_mode = RX_OFF;
	eth_xlnx_gem_set_fast_rx(zc_fast_rx_cb);

	uint32_t ok = 0;
	uint64_t sum_us = 0;
	for (uint32_t i = 0; i < count; i++) {
		hdr->magic = L2BENCH_MAGIC;
		hdr->seq = i;
		hdr->payload_len = payload;
		hdr->flags = 1U;
		zc_ping_seq = i;
		zc_ping_got = false;

		uint64_t t0 = k_cycle_get_64();
		while (eth_xlnx_gem_fast_tx(dev, tx_buf, frame_len) == -EBUSY) {
		}
		uint64_t deadline = t0 + k_us_to_cyc_ceil64(50000ULL);
		while (!zc_ping_got && k_cycle_get_64() < deadline) {
		}
		if (zc_ping_got) {
			uint32_t rtt_us = (uint32_t)k_cyc_to_us_floor64(k_cycle_get_64() - t0);
			ping_rtts_us[ok++] = rtt_us;
			sum_us += rtt_us;
		}
	}

	eth_xlnx_gem_set_fast_rx(NULL);
	if (ok == 0) {
		shell_error(sh, "Zero-copy ping: 0/%u replies", count);
		return -ETIMEDOUT;
	}
	qsort(ping_rtts_us, ok, sizeof(uint32_t), cmp_u32);
	uint32_t p99 = ping_rtts_us[(ok * 99U) / 100U];
	shell_print(sh, "Zero-copy L2 ping (%u/%u ok, payload=%u B): min=%u us avg=%llu us p99=%u us max=%u us",
		    ok, count, payload, ping_rtts_us[0], sum_us / ok, p99, ping_rtts_us[ok - 1]);
	return 0;
}

static int cmd_zctx(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t dst[6];
	uint32_t secs = 5;
	uint32_t payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN;
	struct net_if *iface = net_if_get_default();
	const struct device *dev = net_if_get_device(iface);

	if (argc < 2 || parse_mac(argv[1], dst) < 0) {
		shell_error(sh, "Usage: l2bench zctx <dst_mac> [secs] [payload]");
		return -EINVAL;
	}
	if (argc >= 3) {
		secs = (uint32_t)strtoul(argv[2], NULL, 0);
	}
	if (argc >= 4) {
		payload = (uint32_t)strtoul(argv[3], NULL, 0);
	}
	if (payload > L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN) {
		payload = L2BENCH_MAX_FRAME - L2BENCH_HDR_LEN;
	}

	struct net_eth_hdr *eth = (struct net_eth_hdr *)tx_buf;
	struct l2bench_hdr *hdr = (struct l2bench_hdr *)(tx_buf + sizeof(*eth));
	uint16_t frame_len = (uint16_t)(L2BENCH_HDR_LEN + payload);
	if (frame_len < 60U) {
		frame_len = 60U;
	}
	memcpy(eth->dst.addr, dst, 6);
	memcpy(eth->src.addr, net_if_get_link_addr(iface)->addr, 6);
	eth->type = htons(L2BENCH_ETHERTYPE);
	memset(tx_buf + L2BENCH_HDR_LEN, 0x5A, frame_len - L2BENCH_HDR_LEN);

	uint64_t t0 = k_cycle_get_64();
	uint64_t end = t0 + k_us_to_cyc_ceil64((uint64_t)secs * 1000000ULL);
	uint64_t sent = 0;
	uint32_t seq = 0;

	while (k_cycle_get_64() < end) {
		hdr->magic = L2BENCH_MAGIC;
		hdr->seq = seq;
		hdr->payload_len = payload;
		hdr->flags = 0U;

		int rc = eth_xlnx_gem_fast_tx(dev, tx_buf, frame_len);
		if (rc == 0) {
			sent++;
			seq++;
		}
	}

	uint64_t dt_us = k_cyc_to_us_floor64(k_cycle_get_64() - t0);
	uint64_t total_payload = sent * payload;
	uint64_t bps_bytes = (dt_us > 0) ? (total_payload * 1000000ULL) / dt_us : 0;
	uint64_t mbps_x100 = (bps_bytes * 800ULL) / 1000000ULL;
	uint64_t mbs_x100 = (bps_bytes * 100ULL) / 1000000ULL;
	uint64_t pps = (dt_us > 0) ? (sent * 1000000ULL) / dt_us : 0;

	shell_print(sh, "Zero-copy L2 TX: pkts=%llu payload=%u B/pkt dur=%llu.%03llu s",
		    sent, payload, dt_us / 1000000ULL, (dt_us % 1000000ULL) / 1000ULL);
	shell_print(sh, "  Payload: %llu B/s (%llu.%02llu MB/s | %llu.%02llu Mbps) | %llu pps",
		    bps_bytes, mbs_x100 / 100, mbs_x100 % 100,
		    mbps_x100 / 100, mbps_x100 % 100, pps);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_l2bench,
	SHELL_CMD(rx, &sub_rx, "RX sink/echo/stop/stats", NULL),
	SHELL_CMD(ping, NULL, "Raw L2 ping <mac> [count] [payload]", cmd_ping),
	SHELL_CMD(tx, NULL, "Raw L2 TX blast <mac> [secs] [payload]", cmd_tx),
	SHELL_CMD(zcrx, NULL, "Zero-copy RX <sink|echo|stop>", cmd_zcrx),
	SHELL_CMD(zcping, NULL, "Zero-copy L2 ping <mac> [count] [payload]", cmd_zcping),
	SHELL_CMD(zctx, NULL, "Zero-copy L2 TX <mac> [secs] [payload]", cmd_zctx),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(l2bench, &sub_l2bench, "Raw L2 Ethernet (0x88B5) benchmark", NULL);
