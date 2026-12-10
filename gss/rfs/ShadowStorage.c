// SPDX-License-Identifier: BSD-3-Clause
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "Rfs.h"

#define CARD "/sys/devices/platform/soc/soc:amba/12400000.mmc/mmc_host/mmc0/mmc0:0001"
#define EMMC CARD "/block/mmcblk0"

struct shadow_image {
	const char *wire_name;
	const char *partition;
	const char *device;
	const char *gpt_name;
	uint8_t *shadow;
};

struct rmtfd {
	unsigned id;
	struct shadow_image *image;
};

static struct shadow_image images[] = {
	{ "/boot/modem_fs1", "10", "mmcblk0p10", "modemst1", NULL },
	{ "/boot/modem_fs2", "11", "mmcblk0p11", "modemst2", NULL },
	{ "/boot/modem_fsg", "28", "mmcblk0p28", "fsg", NULL },
};

static struct rmtfd callers[MAX_CALLERS];

static bool attribute_equals(int directory, const char *name, const char *expected)
{
	char value[64];
	return read_text_at(directory, name, value, sizeof(value)) == 0 &&
	       strcmp(value, expected) == 0;
}

static bool has_field(const char *text, const char *key, const char *expected)
{
	size_t key_len = strlen(key), value_len = strlen(expected);
	while (*text) {
		const char *end = strchr(text, '\n');
		size_t length = end ? (size_t)(end - text) : strlen(text);
		if (length == key_len + value_len && !memcmp(text, key, key_len) &&
		    !memcmp(text + key_len, expected, value_len))
			return true;
		if (!end)
			break;
		text = end + 1;
	}
	return false;
}

static int open_partition(int emmc, const struct shadow_image *image)
{
	char uevent[1024], device_id[64], extra, block[64];
	unsigned device_major, device_minor;
	int partition = openat(emmc, image->device, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (partition < 0)
		return -1;
	bool matches = attribute_equals(partition, "partition", image->partition) &&
		       attribute_equals(partition, "size", "6144") &&
		       read_text_at(partition, "uevent", uevent, sizeof(uevent)) == 0 &&
		       has_field(uevent, "PARTNAME=", image->gpt_name) &&
		       has_field(uevent, "DEVNAME=", image->device) &&
		       read_text_at(partition, "dev", device_id, sizeof(device_id)) == 0 &&
		       sscanf(device_id, "%u:%u%c", &device_major, &device_minor, &extra) == 2;
	close(partition);
	if (!matches) {
		errno = EINVAL;
		return -1;
	}

	snprintf(block, sizeof(block), "/dev/block/%s", image->device);
	// Source descriptors never have write access and are closed before QRTR registration.
	int fd = open(block, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat info;
	if (fstat(fd, &info) || !S_ISBLK(info.st_mode) ||
	    major(info.st_rdev) != device_major || minor(info.st_rdev) != device_minor) {
		close(fd);
		errno = EINVAL;
		return -1;
	}
	return fd;
}

static int load_shadow(int emmc, struct shadow_image *image)
{
	int fd = open_partition(emmc, image);
	if (fd < 0)
		return -1;
	uint8_t *contents = mmap(NULL, IMAGE_SIZE, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (contents == MAP_FAILED) {
		close(fd);
		return -1;
	}
	image->shadow = contents;
	if (madvise(contents, IMAGE_SIZE, MADV_DONTDUMP)) {
		close(fd);
		return -1;
	}

	size_t filled = 0;
	while (filled < IMAGE_SIZE) {
		ssize_t count = read(fd, contents + filled, IMAGE_SIZE - filled);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			int error = count ? errno : EIO;
			close(fd);
			errno = error;
			return -1;
		}
		filled += (size_t)count;
	}
	close(fd);
	return 0;
}

int storage_init(void)
{
	int emmc = open(EMMC, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (emmc < 0)
		return -1;
	struct statfs filesystem;
	if (fstatfs(emmc, &filesystem) || filesystem.f_type != SYSFS_MAGIC ||
	    !attribute_equals(AT_FDCWD, CARD "/type", "MMC") ||
	    !attribute_equals(emmc, "removable", "0")) {
		close(emmc);
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < sizeof(images) / sizeof(images[0]); ++i) {
		if (load_shadow(emmc, &images[i])) {
			int error = errno;
			close(emmc);
			storage_exit();
			errno = error;
			return -1;
		}
	}
	close(emmc);
	RFS_LOGI("RFS loaded 3 read-only GPT partitions into RAM");
	return 0;
}

struct rmtfd *storage_open(unsigned node, const char *path)
{
	if (node != GSS_NODE)
		return NULL;
	struct shadow_image *image = NULL;
	for (size_t i = 0; i < sizeof(images) / sizeof(images[0]); ++i) {
		if (strcmp(images[i].wire_name, path) == 0) {
			image = &images[i];
			break;
		}
	}
	if (!image || !image->shadow)
		return NULL;

	struct rmtfd *free_caller = NULL;
	for (unsigned i = 0; i < MAX_CALLERS; ++i) {
		if (callers[i].image == image)
			return &callers[i];
		if (!callers[i].image && !free_caller)
			free_caller = &callers[i];
	}
	if (free_caller) {
		free_caller->id = free_caller - callers;
		free_caller->image = image;
	}
	return free_caller;
}

struct rmtfd *storage_get(unsigned node, int64_t caller_id)
{
	if (node != GSS_NODE || caller_id < 0 || caller_id >= MAX_CALLERS ||
	    !callers[caller_id].image)
		return NULL;
	return &callers[caller_id];
}

void storage_close(struct rmtfd *rmtfd)
{
	rmtfd->image = NULL;
}

int storage_get_caller_id(const struct rmtfd *rmtfd)
{
	return rmtfd->id;
}

void storage_exit(void)
{
	for (size_t i = 0; i < sizeof(images) / sizeof(images[0]); ++i) {
		if (images[i].shadow) {
			munmap(images[i].shadow, IMAGE_SIZE);
			images[i].shadow = NULL;
		}
	}
	memset(callers, 0, sizeof(callers));
}

static bool storage_range_valid(const struct rmtfd *rmtfd, size_t count, off_t offset)
{
	return rmtfd && rmtfd->image && offset >= 0 && (uint64_t)offset <= IMAGE_SIZE &&
	       count <= IMAGE_SIZE - (size_t)offset;
}

ssize_t storage_pread(const struct rmtfd *rmtfd, void *buf, size_t count, off_t offset)
{
	if (!storage_range_valid(rmtfd, count, offset))
		return -EINVAL;
	memcpy(buf, rmtfd->image->shadow + offset, count);
	return count;
}

ssize_t storage_pwrite(struct rmtfd *rmtfd, const void *buf, size_t count, off_t offset)
{
	if (!storage_range_valid(rmtfd, count, offset))
		return -EINVAL;
	memcpy(rmtfd->image->shadow + offset, buf, count);
	return count;
}
