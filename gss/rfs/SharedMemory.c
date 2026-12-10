// SPDX-License-Identifier: BSD-3-Clause
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "Rfs.h"

#define RFS_CLASS "/sys/class/rmtfs/qcom_rmtfs_mem1/"
#define RFS_DEVICE "/dev/qcom_rmtfs_mem1"

struct rmtfs_mem {
	int fd;
};

static bool attribute_is(const char *name, uint64_t expected)
{
	char value[64];
	if (read_text_at(AT_FDCWD, name, value, sizeof(value)))
		return false;
	char *end;
	errno = 0;
	uint64_t found = strtoull(value, &end, 16);
	if (errno || end == value || found != expected)
		return false;
	while (isspace((unsigned char)*end))
		++end;
	return !*end;
}

struct rmtfs_mem *rmtfs_mem_open(void)
{
	char device_id[64], extra;
	unsigned device_major, device_minor;
	if (!attribute_is(RFS_CLASS "phys_addr", RFS_MEM_ADDR) ||
	    !attribute_is(RFS_CLASS "size", RFS_MEM_SIZE) ||
	    !attribute_is(RFS_CLASS "client_id", 1) ||
	    read_text_at(AT_FDCWD, RFS_CLASS "dev", device_id, sizeof(device_id)) ||
	    sscanf(device_id, "%u:%u %c", &device_major, &device_minor, &extra) != 2 ||
	    device_minor != 1) {
		errno = EINVAL;
		return NULL;
	}

	int fd = open(RFS_DEVICE, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat device;
	if (fstat(fd, &device) || !S_ISCHR(device.st_mode) ||
	    major(device.st_rdev) != device_major || minor(device.st_rdev) != device_minor) {
		close(fd);
		errno = EINVAL;
		return NULL;
	}
	struct rmtfs_mem *rmem = malloc(sizeof(*rmem));
	if (!rmem) {
		close(fd);
		return NULL;
	}
	rmem->fd = fd;
	return rmem;
}

void rmtfs_mem_close(struct rmtfs_mem *rmem)
{
	if (rmem) {
		close(rmem->fd);
		free(rmem);
	}
}

int64_t rmtfs_mem_alloc(struct rmtfs_mem *rmem, size_t size)
{
	if (!rmem || !size || size > RFS_MEM_SIZE)
		return -EINVAL;
	return RFS_MEM_ADDR;
}

static bool memory_range_valid(uint64_t address, size_t length)
{
	return address >= RFS_MEM_ADDR && address - RFS_MEM_ADDR <= RFS_MEM_SIZE &&
	       length <= RFS_MEM_SIZE - (address - RFS_MEM_ADDR);
}

ssize_t rmtfs_mem_read(struct rmtfs_mem *rmem, uint64_t address, void *buf, size_t length)
{
	if (!rmem || !memory_range_valid(address, length))
		return -EINVAL;
	return pread(rmem->fd, buf, length, address - RFS_MEM_ADDR);
}

ssize_t rmtfs_mem_write(struct rmtfs_mem *rmem, uint64_t address, const void *buf, size_t length)
{
	if (!rmem || !memory_range_valid(address, length))
		return -EINVAL;
	return pwrite(rmem->fd, buf, length, address - RFS_MEM_ADDR);
}
