/* SPDX-License-Identifier: MIT */
/* The address approved with RESET, in network byte order. */
#pragma once

#include <stdint.h>

#define XI_PEER_DIR "sd:/apps/xi-receiver"
#define XI_PEER_PATH XI_PEER_DIR "/peer.bin"

uint32_t xi_peer_load(const char *path);
int xi_peer_save(const char *path, uint32_t ip);
