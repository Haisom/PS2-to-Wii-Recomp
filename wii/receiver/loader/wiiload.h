/* SPDX-License-Identifier: MIT */
/* Receive a Wiiload 0.5 DOL and its command line in memory. */
#pragma once

#include <stdint.h>

#define XI_WIILOAD_PORT 4299
#define XI_RECEIVER_PATH "sd:/apps/xi-receiver/boot.dol"

/* Only the network starter links image.S. */
extern const uint8_t xi_image[] __attribute__((weak));
extern const uint8_t xi_image_end[] __attribute__((weak));

struct xi_upload {
	uint8_t *data;
	uint32_t room;
	uint32_t size;
	char *args;
	uint32_t capacity;
	int args_size;
};

/* Read exactly the requested length. A short read ends this transfer. */
typedef int (*xi_read_fn)(int fd, void *data, uint32_t length);

const char *xi_wiiload(const uint8_t header[16], int fd, xi_read_fn read_all,
		       struct xi_upload *upload);
const char *xi_check_build(const uint8_t *dol, uint32_t size);

/* Wait for a complete build. Reset cancels the wait. */
int xi_receiver_wait(struct xi_upload *upload, int *reset, uint32_t *peer);
