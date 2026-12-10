// SPDX-License-Identifier: BSD-3-Clause
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "Rfs.h"

#define GSS_REMOTE "/sys/devices/platform/gss/remoteproc"

static bool same_value(int gss, const char *name, const char *expected)
{
	char value[64];
	return read_text_at(gss, name, value, sizeof(value)) == 0 &&
	       strcmp(value, expected) == 0;
}

int gss_open_offline(void)
{
	int parent = open(GSS_REMOTE, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (parent < 0)
		return -1;
	DIR *directory = fdopendir(parent);
	if (!directory) {
		close(parent);
		return -1;
	}
	int result = -1, error = ENOENT;
	struct dirent *entry;
	while ((entry = readdir(directory))) {
		const char *name = entry->d_name;
		if (strncmp(name, "remoteproc", 10) || strlen(name) != 11 ||
		    name[10] < '0' || name[10] > '7')
			continue;
		int candidate = openat(parent, name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (candidate < 0)
			continue;
		if (!same_value(candidate, "name", "apq8064-gss")) {
			close(candidate);
			continue;
		}
		if (result >= 0 || !same_value(candidate, "firmware", "gss.mdt") ||
		    !same_value(candidate, "state", "offline")) {
			close(candidate);
			if (result >= 0)
				close(result);
			result = -1;
			error = EINVAL;
			break;
		}
		result = candidate;
	}
	closedir(directory);
	if (result < 0)
		errno = error;
	return result;
}

int gss_start(int gss)
{
	if (!same_value(gss, "state", "offline")) {
		errno = EBUSY;
		return -1;
	}
	int state = openat(gss, "state", O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
	if (state < 0)
		return -1;
	const char command[] = "start\n";
	ssize_t count = write(state, command, sizeof(command) - 1);
	int error = errno;
	close(state);
	if (count != (ssize_t)(sizeof(command) - 1)) {
		errno = count < 0 ? error : EIO;
		return -1;
	}
	if (!same_value(gss, "state", "running")) {
		errno = EIO;
		return -1;
	}
	return 0;
}
