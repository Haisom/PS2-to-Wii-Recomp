/* SPDX-License-Identifier: MIT */
#pragma once

#include <errno.h>
#include <stdint.h>

/* Give slow Wi-Fi a single budget across startup and address assignment. */
#define XI_LINK_LIMIT_MS 90000u
#define XI_UPLOAD_LIMIT_MS 300000u
#define XI_UPLOAD_IDLE_MS 10000u
#define XI_UPLOAD_WINDOW_MS 15000u

struct xi_upload_watch {
	uint32_t elapsed;
	uint32_t received;
	unsigned int slow;
};

/* Ignore probes, arguments and small tools. Only a paired PC can restart us. */
static inline int xi_upload_slow(struct xi_upload_watch *w, int paired,
				 uint32_t size, uint32_t got, uint32_t elapsed,
				 uint32_t idle)
{
	uint32_t span = elapsed - w->elapsed;
	uint32_t bytes = got - w->received;

	if (!paired || size < 1024u * 1024u || got >= size)
		return 0;
	if (idle >= XI_UPLOAD_IDLE_MS || elapsed >= XI_UPLOAD_LIMIT_MS)
		return 1;
	if (span < XI_UPLOAD_WINDOW_MS)
		return 0;
	w->elapsed = elapsed;
	w->received = got;
	/* Two windows must predict a miss, even after a fast start. */
	if ((uint64_t)bytes * (XI_UPLOAD_LIMIT_MS - elapsed) <
	    (uint64_t)(size - got) * span)
		w->slow++;
	else
		w->slow = 0;
	return w->slow >= 2;
}

static inline int xi_link_status(int status, int has_ip, uint32_t elapsed)
{
	if (status < 0 && status != -EBUSY)
		return status;
	if (status >= 0 && has_ip)
		return 0;
	if (elapsed < XI_LINK_LIMIT_MS)
		return -EBUSY;
	return status < 0 ? -ETIMEDOUT : -EADDRNOTAVAIL;
}
