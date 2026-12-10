// SPDX-License-Identifier: BSD-3-Clause
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include "Rfs.h"

#define GSS_STATUS_PROPERTY "vendor.v500.gss.status"

int set_gss_status(const char *status)
{
	if (__system_property_set(GSS_STATUS_PROPERTY, status) == 0)
		return 0;
	RFS_LOGE("Cannot publish GSS startup status");
	errno = EIO;
	return -1;
}

int read_text_at(int directory, const char *name, char *value, size_t capacity)
{
	int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t count;
	do {
		count = read(fd, value, capacity - 1);
	} while (count < 0 && errno == EINTR);
	int error = errno;
	close(fd);
	if (count < 0) {
		errno = error;
		return -1;
	}
	if (!count || (size_t)count == capacity - 1 || memchr(value, '\0', count)) {
		errno = EIO;
		return -1;
	}
	if (value[count - 1] == '\n')
		--count;
	value[count] = '\0';
	return 0;
}

int64_t monotonic_ms(void)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return -1;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int qrtr_send_packet(int socket, uint32_t node, uint32_t port, const void *data, size_t size)
{
	struct sockaddr_qrtr peer = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
	ssize_t count = sendto(socket, data, size, MSG_DONTWAIT,
			       (const struct sockaddr *)&peer, sizeof(peer));
	if (count < 0)
		return -1;
	if ((size_t)count != size) {
		errno = EIO;
		return -1;
	}
	return 0;
}

int qrtr_wait_server(uint32_t service, uint32_t version, uint32_t node, uint32_t port, int timeout_ms)
{
	int sock = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (sock < 0)
		return -1;
	int result = -1, error;

	struct qrtr_ctrl_pkt lookup = {
		.cmd = htole32(QRTR_TYPE_NEW_LOOKUP),
		.server.service = htole32(service),
	};
	int64_t now = monotonic_ms();
	if (now < 0 || qrtr_send_packet(sock, AP_NODE, QRTR_PORT_CTRL, &lookup, sizeof(lookup)))
		goto out;
	int64_t deadline = now + timeout_ms;
	for (;;) {
		now = monotonic_ms();
		if (now < 0)
			goto out;
		if (now >= deadline) {
			errno = ETIMEDOUT;
			goto out;
		}
		struct pollfd watched = { .fd = sock, .events = POLLIN };
		int ready = poll(&watched, 1, (int)(deadline - now));
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			goto out;
		if (!ready)
			continue;
		if (!(watched.revents & POLLIN)) {
			errno = EIO;
			goto out;
		}
		struct sockaddr_qrtr sender = {};
		struct qrtr_ctrl_pkt event;
		struct iovec iov = { .iov_base = &event, .iov_len = sizeof(event) };
		struct msghdr message = {
			.msg_name = &sender, .msg_namelen = sizeof(sender),
			.msg_iov = &iov, .msg_iovlen = 1,
		};
		ssize_t bytes = recvmsg(sock, &message, 0);
		if (bytes < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			goto out;
		}
		if (bytes == (ssize_t)sizeof(event) && message.msg_namelen == sizeof(sender) &&
		    !(message.msg_flags & MSG_TRUNC) &&
		    sender.sq_family == AF_QIPCRTR && sender.sq_node == AP_NODE &&
		    sender.sq_port == QRTR_PORT_CTRL && le32toh(event.cmd) == QRTR_TYPE_NEW_SERVER &&
		    le32toh(event.server.service) == service &&
		    (le32toh(event.server.instance) & 0xffu) == version &&
		    le32toh(event.server.node) == node && le32toh(event.server.port) == port) {
			result = 0;
			break;
		}
	}
out:
	error = errno;
	close(sock);
	errno = error;
	return result;
}
