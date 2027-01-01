// SPDX-License-Identifier: MIT
// Whether the receiver (wii/receiver) would start a DOL: its own check, on a file.
#include <stdio.h>
#include <stdlib.h>

#include "loader/wiiload.h"

int main(int argc, char **argv) {
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 2;
    const uint32_t room = 20u << 20;
    uint8_t *const dol = malloc(room);
    const uint32_t size = (uint32_t)fread(dol, 1, room, f);
    const char *const why = xi_check_build(dol, size);
    fclose(f);
    free(dol);
    if (why) fprintf(stderr, "The receiver would not take %s: %s\n", argv[1], why);
    return why != NULL;
}
