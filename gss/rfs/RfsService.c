// SPDX-License-Identifier: BSD-3-Clause
#include <errno.h>
#include <endian.h>
#include <libqrtr.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "Rfs.h"

#define QMI_HEADER_SIZE 7
#define TLV_HEADER_SIZE 3

static struct rmtfs_mem *rmem;
static volatile sig_atomic_t stopping;

static uint16_t get_le16(const uint8_t *buf)
{
	return buf[0] | (uint16_t)buf[1] << 8;
}

/* Bound the older codec's input before it reads any descriptor values. */
static bool tlv_valid(unsigned id, unsigned tag, const uint8_t *value, size_t length)
{
	switch (id) {
	case QMI_RMTFS_OPEN:
		return tag == 1 && length > 0 && length < 256 &&
		       !memchr(value, '\0', length);
	case QMI_RMTFS_CLOSE:
	case QMI_RMTFS_GET_DEV_ERROR:
		return tag == 1 && length == 4;
	case QMI_RMTFS_ALLOC_BUFF:
		return (tag == 1 || tag == 2) && length == 4;
	case QMI_RMTFS_RW_IOVEC:
		switch (tag) {
		case 1:
			return length == 4;
		case 2:
		case 4:
			return length == 1 && value[0] <= 1;
		case 3:
			return length > 1 && value[0] &&
			       length == 1u + 12u * value[0];
		}
	}
	return false;
}

static bool request_valid(const uint8_t *data, size_t length, unsigned *id)
{
	if (length < QMI_HEADER_SIZE || data[0] != QMI_REQUEST ||
	    (size_t)get_le16(data + 5) != length - QMI_HEADER_SIZE)
		return false;

	*id = get_le16(data + 3);
	unsigned required = 1;
	if (*id == QMI_RMTFS_ALLOC_BUFF)
		required = 3;
	else if (*id == QMI_RMTFS_RW_IOVEC)
		required = 15;

	unsigned seen = 0;
	for (size_t offset = QMI_HEADER_SIZE; offset < length;) {
		if (length - offset < TLV_HEADER_SIZE)
			return false;
		unsigned tag = data[offset];
		size_t size = get_le16(data + offset + 1);
		offset += TLV_HEADER_SIZE;
		if (tag < 1 || tag > 4 || size > length - offset ||
		    (seen & (1u << (tag - 1))) ||
		    !tlv_valid(*id, tag, data + offset, size))
			return false;
		seen |= 1u << (tag - 1);
		offset += size;
	}
	return seen == required;
}

static void respond(int sock, const struct qrtr_packet *pkt, unsigned id, unsigned txn,
		    const void *response, struct qmi_elem_info *descriptor)
{
	DEFINE_QRTR_PACKET(buf, 256);
	if (qmi_encode_message(&buf, QMI_RESPONSE, id, txn, response, descriptor) < 0) {
		RFS_LOGE("RFS response encoding failed id=%u", id);
		return;
	}
	if (qrtr_send_packet(sock, pkt->node, pkt->port, buf.data, buf.data_len) < 0)
		RFS_LOGE("RFS response send failed id=%u errno=%d", id, errno);
}

static void set_error(struct rmtfs_qmi_result *result, uint16_t error)
{
	result->result = QMI_RESULT_FAILURE_V01;
	result->error = error;
}

static void rmtfs_open(int sock, const struct qrtr_packet *pkt)
{
	struct rmtfs_open_req req = {};
	struct rmtfs_open_resp response = {};
	unsigned txn = 0;
	struct rmtfd *caller = NULL;

	if (qmi_decode_message(&req, &txn, pkt, QMI_REQUEST, QMI_RMTFS_OPEN,
			       rmtfs_open_req_ei) >= 0)
		caller = storage_open(pkt->node, req.path);
	if (caller) {
		response.caller_id = storage_get_caller_id(caller);
		response.caller_id_valid = true;
	} else {
		set_error(&response.result, QMI_ERR_INTERNAL_V01);
	}
	respond(sock, pkt, QMI_RMTFS_OPEN, txn, &response, rmtfs_open_resp_ei);
}

static void rmtfs_close(int sock, const struct qrtr_packet *pkt)
{
	struct rmtfs_close_req req = {};
	struct rmtfs_close_resp response = {};
	unsigned txn = 0;
	struct rmtfd *caller = NULL;

	if (qmi_decode_message(&req, &txn, pkt, QMI_REQUEST, QMI_RMTFS_CLOSE,
			       rmtfs_close_req_ei) >= 0)
		caller = storage_get(pkt->node, req.caller_id);
	if (caller)
		storage_close(caller);
	else
		set_error(&response.result, QMI_ERR_INVALID_ID_V01);
	respond(sock, pkt, QMI_RMTFS_CLOSE, txn, &response, rmtfs_close_resp_ei);
}

static void rmtfs_alloc_buf(int sock, const struct qrtr_packet *pkt)
{
	struct rmtfs_alloc_buf_req req = {};
	struct rmtfs_alloc_buf_resp response = {};
	unsigned txn = 0;
	int64_t address = -EINVAL;

	if (qmi_decode_message(&req, &txn, pkt, QMI_REQUEST, QMI_RMTFS_ALLOC_BUFF,
			       rmtfs_alloc_buf_req_ei) >= 0 &&
	    storage_get(pkt->node, req.caller_id))
		address = rmtfs_mem_alloc(rmem, req.buff_size);
	if (address >= 0) {
		response.buff_address = address;
		response.buff_address_valid = true;
	} else {
		set_error(&response.result, QMI_ERR_INTERNAL_V01);
	}
	respond(sock, pkt, QMI_RMTFS_ALLOC_BUFF, txn, &response, rmtfs_alloc_buf_resp_ei);
}

static bool iovec_valid(const struct rmtfs_iovec_req *req)
{
	if (!req->iovec_len || req->iovec_len > 255 ||
	    req->direction > 1 || req->is_force_sync > 1)
		return false;

	uint64_t total = 0;
	for (size_t i = 0; i < req->iovec_len; ++i) {
		const struct rmtfs_iovec_entry *entry = &req->iovec[i];
		uint64_t offset = (uint64_t)entry->sector_addr * SECTOR_SIZE;
		uint64_t length = (uint64_t)entry->num_sector * SECTOR_SIZE;
		uint64_t address = entry->phys_offset;

		if (!length || offset >= IMAGE_SIZE || length > IMAGE_SIZE - offset ||
		    address < RFS_MEM_ADDR || address - RFS_MEM_ADDR >= RFS_MEM_SIZE ||
		    length > RFS_MEM_SIZE - (address - RFS_MEM_ADDR) ||
		    length > RFS_MEM_SIZE - total)
			return false;
		total += length;
	}
	return true;
}

static int transfer(struct rmtfd *caller, const struct rmtfs_iovec_entry *entry,
		    bool write)
{
	uint8_t buffer[SECTOR_SIZE];
	uint64_t address = entry->phys_offset;
	off_t offset = entry->sector_addr * SECTOR_SIZE;

	for (uint32_t sector = 0; sector < entry->num_sector; ++sector) {
		if (stopping)
			return -EINTR;
		ssize_t count;
		if (write) {
			count = rmtfs_mem_read(rmem, address, buffer, sizeof(buffer));
			if (count == (ssize_t)sizeof(buffer))
				count = storage_pwrite(caller, buffer, sizeof(buffer), offset);
		} else {
			count = storage_pread(caller, buffer, sizeof(buffer), offset);
			if (count == (ssize_t)sizeof(buffer))
				count = rmtfs_mem_write(rmem, address, buffer, sizeof(buffer));
		}
		if (count != (ssize_t)sizeof(buffer))
			return -EIO;
		address += SECTOR_SIZE;
		offset += SECTOR_SIZE;
	}
	return 0;
}

static void rmtfs_iovec(int sock, const struct qrtr_packet *pkt)
{
	struct rmtfs_iovec_req req = {};
	struct rmtfs_iovec_resp response = {};
	unsigned txn = 0;
	struct rmtfd *caller = NULL;

	if (qmi_decode_message(&req, &txn, pkt, QMI_REQUEST, QMI_RMTFS_RW_IOVEC,
			       rmtfs_iovec_req_ei) >= 0)
		caller = storage_get(pkt->node, req.caller_id);

	if (!caller || !iovec_valid(&req)) {
		set_error(&response.result, QMI_ERR_INVALID_ID_V01);
	} else {
		for (size_t i = 0; i < req.iovec_len; ++i) {
			if (transfer(caller, &req.iovec[i], req.direction)) {
				set_error(&response.result, QMI_ERR_INTERNAL_V01);
				break;
			}
		}
	}
	respond(sock, pkt, QMI_RMTFS_RW_IOVEC, txn, &response, rmtfs_iovec_resp_ei);
}

static void rmtfs_get_dev_error(int sock, const struct qrtr_packet *pkt)
{
	struct rmtfs_dev_error_req req = {};
	struct rmtfs_dev_error_resp response = {};
	unsigned txn = 0;

	if (qmi_decode_message(&req, &txn, pkt, QMI_REQUEST, QMI_RMTFS_GET_DEV_ERROR,
			       rmtfs_dev_error_req_ei) >= 0 &&
	    storage_get(pkt->node, req.caller_id))
		response.status_valid = true;
	else
		set_error(&response.result, QMI_ERR_INVALID_ID_V01);
	respond(sock, pkt, QMI_RMTFS_GET_DEV_ERROR, txn, &response,
		rmtfs_dev_error_resp_ei);
}

static int handle_request(int sock)
{
	struct sockaddr_qrtr source = {};
	uint8_t data[4096];
	struct iovec iov = { .iov_base = data, .iov_len = sizeof(data) };
	struct msghdr msg = {
		.msg_name = &source, .msg_namelen = sizeof(source),
		.msg_iov = &iov, .msg_iovlen = 1,
	};
	ssize_t length = recvmsg(sock, &msg, 0);
	if (length < 0)
		return errno == EAGAIN || errno == EINTR ? 0 : -1;
	if (msg.msg_namelen != sizeof(source) || source.sq_family != AF_QIPCRTR ||
	    source.sq_node != GSS_NODE || !source.sq_port || source.sq_port == QRTR_PORT_CTRL)
		return 0;

	unsigned id = 0;
	if ((msg.msg_flags & MSG_TRUNC) || !request_valid(data, length, &id)) {
		return 0;
	}

	struct qrtr_packet packet = {
		.type = QRTR_TYPE_DATA, .node = source.sq_node, .port = source.sq_port,
		.data = data, .data_len = length,
	};
	switch (id) {
	case QMI_RMTFS_OPEN:
		rmtfs_open(sock, &packet);
		break;
	case QMI_RMTFS_CLOSE:
		rmtfs_close(sock, &packet);
		break;
	case QMI_RMTFS_RW_IOVEC:
		rmtfs_iovec(sock, &packet);
		break;
	case QMI_RMTFS_ALLOC_BUFF:
		rmtfs_alloc_buf(sock, &packet);
		break;
	case QMI_RMTFS_GET_DEV_ERROR:
		rmtfs_get_dev_error(sock, &packet);
		break;
	}
	return 0;
}

static void request_exit(int signum)
{
	(void)signum;
	stopping = 1;
}

enum startup_state {
	STARTING,
	READY,
	FAILED,
};

static atomic_int startup_state;

static void *start_gss(void *argument)
{
	int gss = (int)(intptr_t)argument;
	if (gss_start(gss)) {
		RFS_LOGE("GSS start failed (%d)", errno);
		close(gss);
		atomic_store(&startup_state, FAILED);
		return NULL;
	}
	close(gss);

	if (qrtr_wait_server(LOC_SERVICE, LOC_VERSION, GSS_NODE, LOC_PORT, 15000)) {
		RFS_LOGE("GSS LOC v2 publication failed (%d)", errno);
		atomic_store(&startup_state, FAILED);
		return NULL;
	}

	atomic_store(&startup_state, READY);
	return NULL;
}

static int serve(int gss)
{
	struct sockaddr_qrtr local = { .sq_family = AF_QIPCRTR, .sq_node = AP_NODE, .sq_port = AP_PORT };
	int sock = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (sock < 0) {
		close(gss);
		return -1;
	}

	int status = -1, error;
	socklen_t length = sizeof(local);
	if (bind(sock, (const struct sockaddr *)&local, sizeof(local)) ||
	    getsockname(sock, (struct sockaddr *)&local, &length))
		goto out;
	if (length != sizeof(local) || local.sq_family != AF_QIPCRTR ||
	    local.sq_node != AP_NODE || local.sq_port != AP_PORT) {
		errno = EADDRNOTAVAIL;
		goto out;
	}
	const struct qrtr_ctrl_pkt announcement = {
		.cmd = htole32(QRTR_TYPE_NEW_SERVER),
		.server = {
			.service = htole32(RMTFS_SERVICE), .instance = htole32(RMTFS_VERSION),
			.node = htole32(AP_NODE), .port = htole32(AP_PORT),
		},
	};
	if (qrtr_send_packet(sock, AP_NODE, QRTR_PORT_CTRL, &announcement, sizeof(announcement)) ||
	    qrtr_wait_server(RMTFS_SERVICE, RMTFS_VERSION, AP_NODE, AP_PORT, 3000) ||
	    set_gss_status("rfs-ready"))
		goto out;
	RFS_LOGI("RFS ready service=0x0e version=1 node=1 port=1");

	int64_t started = monotonic_ms();
	if (started < 0)
		goto out;
	if (stopping) {
		status = 0;
		goto out;
	}
	atomic_store(&startup_state, STARTING);

	// GSS may issue RFS requests while the remoteproc start write is still pending.
	pthread_t worker;
	error = pthread_create(&worker, NULL, start_gss, (void *)(intptr_t)gss);
	if (error) {
		errno = error;
		goto out;
	}
	pthread_detach(worker);
	gss = -1;
	bool published_ready = false;
	while (!stopping) {
		int state = atomic_load(&startup_state);
		if (state == FAILED) {
			errno = EIO;
			goto out;
		}
		if (state == STARTING) {
			int64_t now = monotonic_ms();
			if (now < 0 || now - started >= 30000) {
				errno = ETIMEDOUT;
				goto out;
			}
		} else if (!published_ready) {
			if (set_gss_status("ready"))
				goto out;
			RFS_LOGI("GSS ready LOC v2 node=0 port=8");
			published_ready = true;
		}
		struct pollfd watched = { .fd = sock, .events = POLLIN };
		int ready = poll(&watched, 1, 1000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			goto out;
		if (watched.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			errno = EIO;
			goto out;
		}
		if ((watched.revents & POLLIN) && handle_request(sock))
			goto out;
	}
	status = 0;
out:
	error = errno;
	if (gss >= 0)
		close(gss);
	close(sock);
	errno = error;
	return status;
}

int main(int argc, char **argv)
{
	(void)argv;
	if (argc != 1)
		return 2;
	if (set_gss_status("starting"))
		return 1;

	struct sigaction action = { .sa_handler = request_exit };
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL)) {
		RFS_LOGE("RFS signal handler setup failed (%d)", errno);
		goto fail;
	}
	int gss = gss_open_offline();
	if (gss < 0) {
		RFS_LOGE("Expected offline V500 GSS unavailable (%d)", errno);
		goto fail;
	}
	if (storage_init()) {
		RFS_LOGE("RFS read-only GPT initialization failed (%d)", errno);
		close(gss);
		goto fail;
	}
	rmem = rmtfs_mem_open();
	if (!rmem) {
		RFS_LOGE("RFS shared memory validation failed (%d)", errno);
		close(gss);
		storage_exit();
		goto fail;
	}

	int status = serve(gss);
	if (status)
		RFS_LOGE("RFS QRTR service ended (%d)", errno);
	rmtfs_mem_close(rmem);
	storage_exit();
	if (!status) {
		set_gss_status("failed");
		return 0;
	}
fail:
	set_gss_status("failed");
	return 1;
}
