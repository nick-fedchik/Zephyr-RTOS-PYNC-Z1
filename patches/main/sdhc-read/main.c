/* SPDX-License-Identifier: Apache-2.0 */
#include <ff.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>

#define FILE_SIZE (1048576U + 13U)
#define FILE_CRC  0x00f73cb1U

static int check_descriptor_boundary(uint8_t *buf)
{
	static uint8_t reference[512] __aligned(CONFIG_SDHC_BUFFER_ALIGNMENT);
	uint32_t sector_size;
	int ret = disk_access_ioctl("SD", DISK_IOCTL_GET_SECTOR_SIZE, &sector_size);

	if (ret != 0 || sector_size != sizeof(reference)) {
		return ret != 0 ? ret : -ENOTSUP;
	}
	ret = disk_access_read("SD", reference, 128, 1);
	if (ret != 0) {
		return ret;
	}
	/* Invert the expected tail so a skipped second descriptor cannot pass. */
	for (size_t i = 0; i < sizeof(reference); i++) {
		buf[65536U + i] = ~reference[i];
	}
	ret = disk_access_read("SD", buf, 0, 129);
	if (ret == 0 && memcmp(buf + 65536U, reference, sizeof(reference)) != 0) {
		return -EIO;
	}
	return ret;
}

int main(void)
{
	static FATFS fat;
	static struct fs_mount_t mount = {
		.type = FS_FATFS, .fs_data = &fat, .mnt_point = "/SD:",
		.flags = FS_MOUNT_FLAG_READ_ONLY | FS_MOUNT_FLAG_NO_FORMAT,
	};
	static uint8_t buf[FILE_SIZE + 1] __aligned(CONFIG_SDHC_BUFFER_ALIGNMENT);
	const char *mode = IS_ENABLED(CONFIG_XLNX_SDHC_ADMA2) ? "ADMA2" : "PIO";
	k_thread_runtime_stats_t before, after;
	struct fs_file_t file;
	int ret;

	fs_file_t_init(&file);
	ret = fs_mount(&mount);
	if (ret != 0) {
		printk("FAIL %s mount: %d\n", mode, ret);
		return ret;
	}
	ret = check_descriptor_boundary(buf);
	if (ret != 0) {
		printk("descriptor boundary read failed: %d\n", ret);
	} else {
		ret = fs_open(&file, "/SD:/TEST.BIN", FS_O_READ);
	}
	if (ret == 0) {
		ret = k_thread_runtime_stats_get(k_current_get(), &before);
		if (ret == 0) {
			int64_t start = k_uptime_get();
			ssize_t n = fs_read(&file, buf, sizeof(buf));
			int64_t elapsed = k_uptime_get() - start;

			ret = k_thread_runtime_stats_get(k_current_get(), &after);
			uint32_t crc = n > 0 ? crc32_ieee(buf, n) : 0U;

			if (n != FILE_SIZE || crc != FILE_CRC) {
				ret = -EIO;
			}
			if (ret == 0) {
				printk("%s bytes=%u crc=%08x read_ms=%lld reader_cycles=%llu\n",
				       mode, (unsigned int)n, crc, elapsed,
				       after.execution_cycles - before.execution_cycles);
			} else {
				printk("read=%ld crc=%08x\n", (long)n, crc);
			}
		}
		int close_ret = fs_close(&file);

		ret = ret != 0 ? ret : close_ret;
	}
	int umount_ret = fs_unmount(&mount);

	ret = ret != 0 ? ret : umount_ret;
	printk("%s %s (%d)\n", ret == 0 ? "PASS" : "FAIL", mode, ret);
	return ret;
}
