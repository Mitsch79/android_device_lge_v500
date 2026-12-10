// SPDX-License-Identifier: BSD-3-Clause
#ifndef V500_GSS_RFS_H
#define V500_GSS_RFS_H

#include <android/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "qmi_rmtfs.h"

#define RFS_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "V500GssRfs", __VA_ARGS__)
#define RFS_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "V500GssRfs", __VA_ARGS__)

#define AP_NODE 1u
#define AP_PORT 1u
#define GSS_NODE 0u
#define RMTFS_SERVICE 0x0eu
#define RMTFS_VERSION 1u
#define LOC_SERVICE 0x10u
#define LOC_VERSION 2u
#define LOC_PORT 8u

#define SECTOR_SIZE 512u
#define MAX_CALLERS 10
#define IMAGE_SECTORS 6144u
#define IMAGE_SIZE (IMAGE_SECTORS * SECTOR_SIZE)
#define RFS_MEM_ADDR UINT64_C(0x8ff00000)
#define RFS_MEM_SIZE UINT64_C(0x40000)

int read_text_at(int directory, const char *name, char *value, size_t capacity);
int64_t monotonic_ms(void);
int set_gss_status(const char *status);
int qrtr_send_packet(int socket, uint32_t node, uint32_t port, const void *data, size_t size);
int qrtr_wait_server(uint32_t service, uint32_t version, uint32_t node, uint32_t port, int timeout_ms);

int gss_open_offline(void);
int gss_start(int gss);

struct rmtfs_mem;
struct rmtfs_mem *rmtfs_mem_open(void);
void rmtfs_mem_close(struct rmtfs_mem *rmem);
int64_t rmtfs_mem_alloc(struct rmtfs_mem *rmem, size_t size);
ssize_t rmtfs_mem_read(struct rmtfs_mem *rmem, uint64_t address, void *buf, size_t length);
ssize_t rmtfs_mem_write(struct rmtfs_mem *rmem, uint64_t address, const void *buf, size_t length);

struct rmtfd;
int storage_init(void);
struct rmtfd *storage_open(unsigned node, const char *path);
struct rmtfd *storage_get(unsigned node, int64_t caller_id);
void storage_close(struct rmtfd *rmtfd);
int storage_get_caller_id(const struct rmtfd *rmtfd);
void storage_exit(void);
ssize_t storage_pread(const struct rmtfd *rmtfd, void *buf, size_t count, off_t offset);
ssize_t storage_pwrite(struct rmtfd *rmtfd, const void *buf, size_t count, off_t offset);

#endif
