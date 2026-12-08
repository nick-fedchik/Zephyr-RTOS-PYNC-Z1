/* SPDX-License-Identifier: Apache-2.0 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

/* The debugger preloads the image after DDR init but before Zephyr starts. */
static uint8_t __aligned(32) __noinit bitstream[4 * 1024 * 1024];

int main(void)
{
	printk("PCAP test buffer: %p (%zu bytes)\n", bitstream, sizeof(bitstream));
	return 0;
}
