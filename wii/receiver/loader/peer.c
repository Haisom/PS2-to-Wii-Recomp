/* SPDX-License-Identifier: MIT */
#include "peer.h"

#include <stdio.h>
#include <string.h>
#include <zlib.h>

/* The PC can also stage this file. Keep the checksum in network order. */
static int make_record(uint8_t *record, uint32_t ip)
{
	uint32_t check;

	memcpy(record, "XIP1", 4);
	memcpy(record + 4, &ip, 4);
	if (!record[4] || record[4] == 127 || record[4] >= 224)
		return 0;
	check = crc32(0, record, 8);
	for (int i = 0; i < 4; i++)
		record[8 + i] = (uint8_t)(check >> (24 - 8 * i));
	return 1;
}

uint32_t xi_peer_load(const char *path)
{
	uint8_t record[12], expected[12];
	uint32_t ip;
	FILE *f = fopen(path, "rb");
	int ok;

	if (!f)
		return 0;
	ok = fread(record, 1, sizeof(record), f) == sizeof(record) &&
	     fgetc(f) == EOF && !ferror(f);
	if (fclose(f) || !ok)
		return 0;
	memcpy(&ip, record + 4, 4);
	if (!make_record(expected, ip) ||
	    memcmp(record, expected, sizeof(record)))
		return 0;
	return ip;
}

int xi_peer_save(const char *path, uint32_t ip)
{
	uint8_t record[12];
	FILE *f;
	int ok;

	if (!make_record(record, ip))
		return 0;
	f = fopen(path, "wb");
	if (!f)
		return 0;
	ok = fwrite(record, 1, sizeof(record), f) == sizeof(record);
	return !fclose(f) && ok && xi_peer_load(path) == ip;
}
