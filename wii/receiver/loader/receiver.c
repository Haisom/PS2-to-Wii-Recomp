/*
 * SPDX-License-Identifier: MIT
 * The SD receiver's network worker. The video thread watches for Reset
 * and for IOS calls that stop returning.
 */
#include <errno.h>
#include <fcntl.h>
#include <gccore.h>
#include <network.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ogc/lwp_watchdog.h>

#include "wiiload.h"
#include "return_area.h"
#include "retry.h"

struct receiver {
	struct xi_upload *upload;
	int *reset;
	uint32_t peer;
	uint32_t last;
	int done;
	int restart;
};

static struct receiver rx;

static uint32_t now_ms(void)
{
	return (uint32_t)ticks_to_millisecs(gettime());
}

static int running(void)
{
	__atomic_store_n(&rx.last, now_ms(), __ATOMIC_RELAXED);
	return !__atomic_load_n(rx.reset, __ATOMIC_RELAXED);
}

static void print_ip(uint32_t ip)
{
	ip = ntohl(ip);
	printf("%u.%u.%u.%u", (unsigned int)(ip >> 24),
	       (unsigned int)(ip >> 16) & 255, (unsigned int)(ip >> 8) & 255,
	       (unsigned int)ip & 255);
}

static int valid_ip(uint32_t ip)
{
	ip = ntohl(ip);
	return ip >= 0x01000000u && ip < 0xe0000000u;
}

/* Poll status so a fast IOS callback cannot beat net_init's sleep. */
static int connect_wii(uint32_t *ip, uint32_t start)
{
	int waiting = 0;
	int rc = net_init_async(NULL, NULL);

	if (rc < 0 && rc != -EBUSY) {
		printf("  net_init_async returned %d.\n", rc);
		return rc;
	}
	while (running()) {
		int step;

		rc = net_get_status();
		if (rc >= 0) {
			*ip = net_gethostip();
			if (!waiting && !valid_ip(*ip)) {
				printf("  Waiting for IP...\n");
				waiting = 1;
			}
		}
		step = xi_link_status(rc, valid_ip(*ip), now_ms() - start);
		if (step != -EBUSY) {
			if (rc < 0 && rc != -EBUSY)
				printf("  net_get_status returned %d.\n", rc);
			else if (step < 0)
				printf("  Receiver timed out waiting for %s.\n",
				       waiting ? "an IP address" : "Wi-Fi");
			return step;
		}
		usleep(waiting ? 250000 : 50000);
	}
	return -ECANCELED;
}

static int read_all(int fd, void *data, uint32_t n)
{
	struct xi_upload_watch watch = { 0 };
	uint32_t start = now_ms(), last = start;
	uint8_t *dst = data;
	uint32_t got = 0;

	while (got < n && running()) {
		struct pollsd p = { fd, POLLIN, 0 };
		uint32_t now = now_ms();
		uint32_t count = n - got;
		int rc;

		if (xi_upload_slow(&watch, !!rx.peer, n, got, now - start,
				   now - last)) {
			rx.restart = 1;
			return 0;
		}
		if (now - last >= XI_UPLOAD_IDLE_MS ||
		    now - start >= XI_UPLOAD_LIMIT_MS)
			return 0;
		rc = net_poll(&p, 1, 200);
		if (!rc || rc == -EINTR)
			continue;
		/* FIN may arrive with the last unread bytes. */
		if (rc < 0 || !(p.revents & (POLLIN | POLLHUP)))
			return 0;
		if (count > 32768)
			count = 32768;
		rc = net_recv(fd, dst + got, count, 0);
		if (rc == -EAGAIN || rc == -EINTR)
			continue;
		if (rc <= 0)
			return 0;
		last = now_ms();
		if ((got >> 20) != ((got + rc) >> 20))
			printf(".");
		got += rc;
	}
	return got == n;
}

static int take_build(int fd, uint32_t peer)
{
	/* IOS takes its heap from MEM2 when the network starts. */
	uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31) & ~(uintptr_t)31;
	uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
	uint8_t header[16];
	const char *why;

	if (!peer || (rx.peer && rx.peer != peer)) {
		printf("  Ignored a different PC.\n");
		return 0;
	}
	/* IOS uses flag 4 for nonblocking sockets. */
	if (net_fcntl(fd, F_SETFL, 4) < 0)
		return 0;
	if (!read_all(fd, header, sizeof(header)))
		return 0;
	if (!memcmp(header, "XI-RECEIVER-INFO", 16)) {
		struct pollsd p = { fd, POLLIN, 0 };
		char reply[48];
		int len = snprintf(reply, sizeof(reply), "XI-READY %u %d\n",
				   (unsigned int)xi_return_area()->runs,
				   !!rx.peer);

		net_send(fd, reply, len, 0);
		net_poll(&p, 1, 250);
		return 0;
	}
	printf("  Receiving from ");
	print_ip(peer);
	rx.upload->data = (uint8_t *)lo;
	rx.upload->room = hi > lo ? hi - lo : 0;
	why = xi_wiiload(header, fd, read_all, rx.upload);
	if (rx.restart) {
		puts("\n  Upload too slow. Discarding this build.");
		return 0;
	}
	if (why) {
		printf("\n  %s. Waiting again.\n", why);
		return 0;
	}
	printf("\n  Received %u KB.\n", (unsigned int)(rx.upload->size / 1024));
	rx.peer = peer;
	return 1;
}

static int listen_for_build(int server, uint32_t ip)
{
	struct sockaddr_in at = {
		.sin_len = sizeof(at),
		.sin_family = AF_INET,
		.sin_port = htons(XI_WIILOAD_PORT),
		.sin_addr.s_addr = ip,
	};
	uint32_t last = now_ms();
	int missed = 0, one = 1;
	int rc;

	net_setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	rc = net_bind(server, (struct sockaddr *)&at, sizeof(at));
	if (rc >= 0)
		rc = net_listen(server, 1);
	if (rc >= 0)
		rc = net_fcntl(server, F_SETFL, 4);
	if (rc < 0)
		return rc;
	printf("\n  Ready for Wiiload on ");
	print_ip(ip);
	printf(":%d\n  Reset returns to the Homebrew Channel.\n",
	       XI_WIILOAD_PORT);
	if (rx.peer) {
		printf("  Accepting builds from ");
		print_ip(rx.peer);
		printf("\n");
	}
	while (running()) {
		struct pollsd p = { server, POLLIN, 0 };
		struct sockaddr_in from = { 0 };
		socklen_t len = sizeof(from);
		int fd, ok;

		if (now_ms() - last >= 5000) {
			uint32_t current = net_gethostip();

			if (current == ip)
				missed = 0;
			else if (valid_ip(current) || ++missed == 2)
				return -ENETRESET;
			last = now_ms();
		}
		rc = net_poll(&p, 1, 250);
		if (!rc || rc == -EINTR)
			continue;
		if (rc < 0 || !(p.revents & POLLIN))
			return rc < 0 ? rc : -ENETRESET;
		fd = net_accept(server, (struct sockaddr *)&from, &len);
		if (fd == -EINTR || fd == -EAGAIN || fd == -ECONNABORTED)
			continue;
		if (fd < 0)
			return fd;
		ok = take_build(fd, from.sin_addr.s_addr);
		net_close(fd);
		if (rx.restart)
			return -ENETDOWN;
		if (ok)
			return 0;
	}
	return -ECANCELED;
}

static void *network_loop(void *arg)
{
	uint32_t start = now_ms();
	int delay = 2;
	int done = 1;

	(void)arg;
	while (running()) {
		uint32_t ip = 0;
		int rc;

		printf("  Connecting to the network...\n");
		rc = connect_wii(&ip, start);
		if (!rc && running()) {
			int server = net_socket(AF_INET, SOCK_STREAM, 0);

			delay = 2;
			rc = server;
			if (server >= 0) {
				rc = listen_for_build(server, ip);
				net_close(server);
			}
			start = now_ms();
		}
		net_deinit();
		if (!rc || !running())
			break;
		if (rx.restart || now_ms() - start >= XI_LINK_LIMIT_MS) {
			done = -ENETDOWN;
			break;
		}
		printf("  Retrying in %d s (error %d).\n", delay, rc);
		for (int i = 0; i < delay * 10 && running(); i++)
			usleep(100000);
		if (delay < 8)
			delay *= 2;
	}
	__atomic_store_n(&rx.done, done, __ATOMIC_RELEASE);
	return NULL;
}

int xi_receiver_wait(struct xi_upload *upload, int *reset, uint32_t *peer)
{
	static uint8_t stack[32768] __attribute__((aligned(32)));
	lwp_t thread;

	rx = (struct receiver){
		.upload = upload,
		.reset = reset,
		.peer = *peer,
		.last = now_ms(),
	};
	if (LWP_CreateThread(&thread, network_loop, NULL, stack, sizeof(stack),
			     60))
		return -ENOMEM;
	while (!__atomic_load_n(&rx.done, __ATOMIC_ACQUIRE)) {
		uint32_t last = __atomic_load_n(&rx.last, __ATOMIC_RELAXED);

		if (now_ms() - last >= 60000)
			return -ETIMEDOUT;
		VIDEO_WaitVSync();
	}
	LWP_JoinThread(thread, NULL);
	if (__atomic_load_n(reset, __ATOMIC_RELAXED))
		return -ECANCELED;
	if (rx.done < 0)
		return rx.done;
	if (!*peer) {
		uint32_t start = now_ms();

		printf("\n  Trust builds from ");
		print_ip(rx.peer);
		printf(" and remember it on SD?\n");
		printf("  Tap RESET within 45 seconds to approve.\n");
		printf("  Otherwise this build will be discarded.\n");
		while (!__atomic_load_n(reset, __ATOMIC_RELAXED)) {
			if (now_ms() - start >= 45000)
				return -EACCES;
			VIDEO_WaitVSync();
		}
		__atomic_store_n(reset, 0, __ATOMIC_RELAXED);
		*peer = rx.peer;
	}
	return 0;
}
