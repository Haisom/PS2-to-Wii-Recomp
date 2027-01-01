/*
 * SPDX-License-Identifier: MIT
 * Exercise the receiver with complete and interrupted Wiiload streams.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include "loader/peer.h"
#include "loader/retry.h"
#include "loader/return_area.h"
#include "loader/wiiload.h"

static uint8_t dol[320], stream[1024], output[1024];
static uint32_t pos, limit;
static char args[128];
static struct xi_upload upload = {
	.data = output,
	.room = sizeof(output),
	.args = args,
	.capacity = sizeof(args),
};

static int read_all(int fd, void *dst, uint32_t n)
{
	(void)fd;
	if (n > limit - pos)
		return 0;
	memcpy(dst, stream + pos, n);
	pos += n;
	return 1;
}

static void put32(uint8_t *p, uint32_t n)
{
	p[0] = n >> 24;
	p[1] = n >> 16;
	p[2] = n >> 8;
	p[3] = n;
}

static uint32_t packet(const char *options, uint32_t n, int compressed)
{
	uLongf wire = 512;

	memcpy(stream, "HAXX\0\5", 6);
	stream[6] = 0;
	stream[7] = n;
	if (compressed) {
		assert(compress(stream + 16, &wire, dol, sizeof(dol)) == Z_OK);
	} else {
		wire = sizeof(dol);
		memcpy(stream + 16, dol, wire);
	}
	put32(stream + 8, wire);
	put32(stream + 12, compressed ? sizeof(dol) : 0);
	memcpy(stream + 16 + wire, options, n);
	return 16 + wire + n;
}

static int receive(uint32_t length)
{
	limit = length;
	pos = 16;
	upload.size = 0;
	return length >= pos && !xi_wiiload(stream, 0, read_all, &upload);
}

static void test_peer(void)
{
	char path[] = "/tmp/xi-peer-XXXXXX";
	uint8_t bytes[] = { 192, 168, 1, 5 };
	uint8_t record[12];
	uint32_t ip;
	int fd = mkstemp(path);
	FILE *f;

	assert(fd >= 0 && !close(fd));
	memcpy(&ip, bytes, sizeof(ip));
	assert(!xi_peer_load(path));
	assert(!xi_peer_save(path, 0));
	assert(xi_peer_save(path, ip));
	assert(xi_peer_load(path) == ip);
	f = fopen(path, "rb");
	assert(f && fread(record, 1, 12, f) == 12 && !fclose(f));
	for (size_t i = 0; i < sizeof(record); i++) {
		f = fopen(path, "wb");
		assert(f && fwrite(record, 1, i, f) == i && !fclose(f));
		assert(!xi_peer_load(path));
	}
	record[6] ^= 1;
	f = fopen(path, "wb");
	assert(f && fwrite(record, 1, 12, f) == 12 && !fclose(f));
	assert(!xi_peer_load(path));
	assert(xi_peer_save(path, ip));
	f = fopen(path, "ab");
	assert(f && fputc(0, f) == 0 && !fclose(f));
	assert(!xi_peer_load(path));
	assert(!remove(path) && !xi_peer_load(path));
	puts("PASS saved address, missing file and damaged records");
}

static void test_link(void)
{
	assert(xi_link_status(-EBUSY, 0, 30000) == -EBUSY);
	assert(xi_link_status(0, 0, 60000) == -EBUSY);
	assert(xi_link_status(0, 1, 60001) == 0);
	assert(xi_link_status(-ETIMEDOUT, 0, 5000) == -ETIMEDOUT);
	assert(xi_link_status(-EBUSY, 0, 90000) == -ETIMEDOUT);
	assert(xi_link_status(0, 0, 90000) == -EADDRNOTAVAIL);
	assert(xi_link_status(0, 1, 90000) == 0);
	puts("PASS slow startup, late address and network timeouts");
}

static void test_upload_rate(void)
{
	const uint32_t size = 8 * 1024 * 1024;
	struct xi_upload_watch w = { 0 };

	assert(!xi_upload_slow(&w, 0, size, 10, 300000, 10000));
	assert(!xi_upload_slow(&w, 1, 16, 0, 15000, 15000));
	assert(!xi_upload_slow(&w, 1, 8192, 2, 15000, 15000));
	assert(!xi_upload_slow(&w, 1, size, size, 300000, 10000));
	assert(!xi_upload_slow(&w, 1, size, 10, 10000, 9999));
	assert(xi_upload_slow(&w, 1, size, 10, 10001, 10000));
	assert(xi_upload_slow(&w, 1, size, size - 1, 300000, 0));

	assert(!xi_upload_slow(&w, 1, size, 100000, 15000, 0));
	assert(!xi_upload_slow(&w, 1, size, 200000, 29999, 0));
	assert(xi_upload_slow(&w, 1, size, 200000, 30000, 0));

	w = (struct xi_upload_watch){ 0 };
	assert(!xi_upload_slow(&w, 1, size, 100000, 15000, 0));
	assert(!xi_upload_slow(&w, 1, size, 2000000, 30000, 0));
	assert(!xi_upload_slow(&w, 1, size, 2100000, 45000, 0));
	assert(xi_upload_slow(&w, 1, size, 2200000, 60000, 0));

	w = (struct xi_upload_watch){ 0 };
	assert(!xi_upload_slow(&w, 1, size, size - 30000, 15000, 0));
	assert(!xi_upload_slow(&w, 1, size, size - 20000, 30000, 0));
	assert(!xi_upload_slow(&w, 1, size, size - 10000, 45000, 0));
	puts("PASS slow uploads, recovery, small requests and completion");
}

int main(void)
{
	static const char opts[] = "--game\0sd:/xi/FINAL FANTASY XI\0";
	static const char named[] = "xi.dol\0--game\0sd:/xi/FINAL FANTASY XI\0";
	uint32_t len;

	test_peer();
	test_link();
	test_upload_rate();
	put32(dol, 256);
	put32(dol + 72, 0x80003f00);
	put32(dol + 144, 64);
	put32(dol + 224, 0x80003f00);
	memcpy(dol + 260, "_arg", 4);
	for (int z = 0; z <= 1; z++) {
		len = packet(named, sizeof(named), z);
		for (uint32_t i = 0; i < len; i++)
			assert(!receive(i) && !upload.size);
		assert(receive(len));
		assert(upload.size == sizeof(dol));
		assert(!memcmp(output, dol, sizeof(dol)));
		assert(upload.args_size == sizeof(opts) - 1);
		assert(!memcmp(args, opts, sizeof(opts) - 1));
		assert(receive(packet(opts, sizeof(opts), z)));
		assert(!memcmp(args, opts, sizeof(opts) - 1));
		assert(receive(packet("xi.dol\0", 8, z)));
		assert(!upload.args_size);
	}
	len = packet("", 0, 1);
	stream[16] ^= 1;
	assert(!receive(len));
	len = packet("bad", 3, 0);
	assert(!receive(len));
	len = packet("", 0, 0);
	put32(stream + 8, UINT32_MAX);
	assert(!receive(len));
	len = packet("", 0, 0);
	stream[0] = 'Z';
	assert(!receive(len));
	put32(dol + 224, 0x80008000);
	assert(!receive(packet("", 0, 0)));
	put32(dol + 224, 0x80003f00);
	put32(dol + 216, XI_RETURN_AT);
	put32(dol + 220, 32);
	assert(!receive(packet("", 0, 0)));
	put32(dol + 220, 0);
	assert(receive(packet("", 0, 1)));
	puts("PASS Wiiload DOL, compressed data, options and recovery");
	return 0;
}
