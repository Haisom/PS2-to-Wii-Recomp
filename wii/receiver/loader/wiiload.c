/*
 * SPDX-License-Identifier: MIT
 * Read a Wiiload 0.5 upload and check it before handing it to go.S.
 */
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "wiiload.h"
#include "../launcher/launcher_core.h"

#define MAX_BUILD (20u * 1024u * 1024u)

static uint32_t big32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

/* go.S uses word copies. XI places all its sections in MEM1. */
const char *xi_check_build(const uint8_t *dol, uint32_t size)
{
	const char *why = xi_dol_check(dol, size, 0x90000000u);
	uint32_t entry;
	int found = 0;

	if (why)
		return why;
	entry = xi_dol_entry(dol);
	for (int i = 0; i < 19; i++) {
		uint32_t at = big32(dol + (i == 18 ? 216 : 72 + i * 4));
		uint32_t n = big32(dol + (i == 18 ? 220 : 144 + i * 4));
		uint32_t off = big32(dol + i * 4);

		if (!n)
			continue;
		if (at >= XI_DOL_ARGS_AT || (at & 3))
			return "Expected an aligned XI build in MEM1";
		if (i == 18)
			continue;
		if (off < 256 || (off & 3) || ((n + 3) & ~3u) > size - off)
			return "Invalid section layout";
		if (i < 7 && entry >= at && n >= 20 && entry - at <= n - 20 &&
		    !(entry & 3) &&
		    !memcmp(dol + off + (entry - at) + 4, "_arg", 4))
			found = 1;
	}
	return found ? NULL : "Missing libogc entry point";
}

static const char *read_args(int fd, xi_read_fn read_all, struct xi_upload *u,
			     uint32_t n)
{
	char *args = u->args;
	uint32_t skip;

	if (!n)
		return NULL;
	if (!read_all(fd, args, n))
		return "Incomplete arguments";
	if (n < 2 || args[n - 1] || args[n - 2])
		return "Invalid arguments";
	/* Some clients omit the filename when sending launch options. */
	skip = strlen(args);
	if (skip >= 4 && !strcasecmp(args + skip - 4, ".dol") && *args != '-' &&
	    !strchr(args, '='))
		skip++;
	else
		skip = 0;
	u->args_size = (int)(n - skip - 1);
	memmove(args, args + skip, u->args_size);
	return NULL;
}

const char *xi_wiiload(const uint8_t header[16], int fd, xi_read_fn read_all,
		       struct xi_upload *u)
{
	uint32_t args, wire, size;
	const char *why;

	u->size = 0;
	u->args_size = 0;
	if (memcmp(header, "HAXX\0\5", 6))
		return "Expected Wiiload 0.5";
	args = (uint32_t)header[6] << 8 | header[7];
	wire = big32(header + 8);
	size = big32(header + 12);
	if (args > u->capacity || !wire || wire > MAX_BUILD ||
	    size > MAX_BUILD || size > u->room || wire > u->room - size)
		return "Upload too large or empty";
	/* Compressed input sits above the output in the same MEM2 arena. */
	if (!read_all(fd, u->data + size, wire))
		return "Interrupted transfer";
	why = read_args(fd, read_all, u, args);
	if (why)
		return why;
	if (size) {
		uLongf out = size;
		uLong in = wire;

		if (uncompress2(u->data, &out, u->data + size, &in) != Z_OK ||
		    out != size || in != wire)
			return "Invalid compressed build";
	} else {
		size = wire;
	}
	why = xi_check_build(u->data, size);
	if (!why)
		u->size = size;
	return why;
}
