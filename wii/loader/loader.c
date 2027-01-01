// SPDX-License-Identifier: MIT
// The Homebrew Channel's app for a PS2 title on the Wii. The runner (program.dol beside this boot.dol) is larger than
// the Homebrew Channel lists or loads (a whole game's is 24 MB, with a code section in MEM2), so this small program reads
// it from the card into MEM2, shuts libogc down and has a few dozen instructions of its own (go.S), copied to the top
// of MEM1, put the program's sections in place, clear its bss and start it. The Homebrew Channel's reload stub at
// 0x80001800 is left alone: HOME in the program goes back to the Homebrew Channel (a network run's loader puts its own
// stub there instead, wl/platform/return_area.h: every exit comes back to it). The loader's own arguments (its
// meta.xml's) go to the program as the Homebrew Channel gives them, through the program's argument block (libogc's
// struct __argv after its entry's first word); --program=<path> among them names another program.dol (a second app
// that runs the same program with other options: no second copy of it).
// --program=net:<port> takes the program from the network instead (wii/tools/wii_net_run.py): the loader listens on that
// port, the PC sends "PROGRAM <size> <crc32>\n"; when the copy kept on the card (sd:/ps2/net_program.dol, its CRC-32
// checked) is that program the loader answers "HAVE\n" and reads it, else "SEND\n", takes the bytes, answers "OK\n"
// and keeps them on the card for the next run (23 MB over the Wii's Wi-Fi is ~50 s, off the card a few). The runs of a
// test are sent from the PC by wiiload, nothing of them copied to the card by hand.
#include <errno.h>
#include <fat.h>
#include <gccore.h>
#include <network.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// A DOL's header: seven text sections, eleven data sections (offsets in the file, addresses, sizes), the bss, the entry
typedef struct {
    uint32_t off[18], addr[18], size[18];
    uint32_t bss_addr, bss_size, entry;
    uint32_t pad[7];
} DolHeader;
_Static_assert(sizeof(DolHeader) == 0x100, "a DOL's header is 256 bytes");

#include "../wl/platform/return_area.h"

extern const uint8_t ps2wii_go[], ps2wii_go_end[];
extern const uint8_t ps2wii_ret[], ps2wii_ret_end[];  // (return_stub.S: the stub's start, go.S's code behind it)
#define GO_AT 0x817F0000u   // (where go.S runs from: above what a program's sections take, below MEM1's end)
#define GO_ROOM 0x1000u
#define ARGS_AT 0x817E0000u // (the program's command line, below go.S: libogc reads it before main, and lays its
#define ARGS_ROOM 0x10000u  // argv array after it)

static void *g_xfb;

static void say_init(void) {
    VIDEO_Init();
    GXRModeObj *mode = VIDEO_GetPreferredMode(NULL);
    g_xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    console_init(g_xfb, 20, 20, mode->fbWidth, mode->xfbHeight, mode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(g_xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

static int stub_is_ours(void);
static int g_card;  // (the SD card mounted: needed to read program.dol, only for the network's copy otherwise)
static int g_net_run;  // (a run sent over the network: its failure is written to the card for the next run to say)

// ---- the way back to this loader (wl/platform/return_area.h) ----
static int stub_is_ours(void) {
    return memcmp((const void *)(WL_RETURN_STUB + 4u), "STUBHAXX", 8) == 0 && *(const volatile uint32_t *)(WL_RETURN_STUB + 12u) == WL_RETURN_MAGIC;
}
static volatile int g_reset;  // (the console's reset button, seen by the network's waits: back to the Homebrew Channel)
static void on_reset(u32 irq, void *ctx) {
    (void)irq;
    (void)ctx;
    g_reset = 1;
}
// The Homebrew Channel's stub put back when this loader's is at 0x80001800, then libogc's exit to it
static void back_to_hbc(void) {
    volatile WlReturnArea *const a = wl_return_area();
    printf("\n  Reset: back to the Homebrew Channel.\n");
    if (stub_is_ours() && a->hbc_saved) {
        memcpy((void *)WL_RETURN_STUB, (const void *)a->hbc_stub, WL_RETURN_STUB_BYTES);
        DCFlushRange((void *)WL_RETURN_STUB, WL_RETURN_STUB_BYTES);
        ICInvalidateRange((void *)WL_RETURN_STUB, WL_RETURN_STUB_BYTES);
    }
    a->magic = 0;  // (the area no longer holds a loader: a program after this takes MEM2 whole again)
    DCFlushRange((void *)WL_RETURN_AT, 32);
    exit(0);
}

// (a message, then back to the Homebrew Channel after a few seconds; a network run's also to sd:/ps2/loader-fail.txt,
// which the runner's next start logs, so that the PC learns it)
static void fail(const char *what) {
    printf("\n%s\n\nBack to %s in 5 seconds.\n", what, stub_is_ours() ? "this loader" : wl_return_area_receivers() ? "the receiver" : "the Homebrew Channel");
    if (g_net_run && (g_card || (g_card = fatInitDefault()))) {
        FILE *f = fopen("sd:/ps2/loader-fail.txt", "wb");
        if (f) {
            fprintf(f, "%s\n", what);
            fclose(f);
        }
    }
    for (int i = 0; i < 300; ++i) VIDEO_WaitVSync();
    exit(1);
}

#define NET_COPY "sd:/ps2/net_program.dol"
#define NET_COPY_CRC "sd:/ps2/net_program.crc"

static uint32_t g_crc_table[256];
static uint32_t crc32_more(uint32_t crc, const uint8_t *p, uint32_t n) {
    if (!g_crc_table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            g_crc_table[i] = c;
        }
    uint32_t c = ~crc;
    for (uint32_t i = 0; i < n; ++i) c = g_crc_table[(c ^ p[i]) & 255u] ^ (c >> 8);
    return ~c;
}
static uint32_t crc32_of(const uint8_t *p, uint32_t n) { return crc32_more(0, p, n); }

// The copy on the card into `buf` when it is `n` bytes with CRC-32 `crc`; false otherwise
static int net_copy_read(uint8_t *buf, uint32_t n, uint32_t crc) {
    FILE *f = fopen(NET_COPY_CRC, "rb");
    if (!f) return 0;
    char text[32] = {0};
    const size_t got = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (!got || strtoul(text, NULL, 16) != crc) return 0;
    f = fopen(NET_COPY, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    int ok = size == (long)n;
    for (uint32_t at = 0; ok && at < n;) {
        const uint32_t step = n - at < (1u << 20) ? n - at : (1u << 20);
        ok = fread(buf + at, 1, step, f) == step;
        at += step;
    }
    fclose(f);
    return ok && crc32_of(buf, n) == crc;
}

// The copy kept for the next run: the program, then its CRC (an interrupted write leaves no CRC that matches)
static void net_copy_write(const uint8_t *buf, uint32_t n, uint32_t crc) {
    remove(NET_COPY_CRC);
    FILE *f = fopen(NET_COPY, "wb");
    if (!f) return;
    const int ok = fwrite(buf, 1, n, f) == n;
    fclose(f);
    if (!ok) return;
    f = fopen(NET_COPY_CRC, "wb");
    if (!f) return;
    fprintf(f, "%08x\n", (unsigned)crc);
    fclose(f);
}

// (a line of the exchange, a byte at a time: they are short; "" when the PC closed)
static void recv_line(s32 c, char *line, uint32_t room) {
    uint32_t used = 0;
    while (used + 1 < room) {
        const s32 r = net_recv(c, line + used, 1, 0);
        if (r <= 0 || line[used] == '\n') break;
        ++used;
    }
    line[used] = '\0';
}
static int recv_all(s32 c, uint8_t *to, uint32_t n) {
    for (uint32_t got = 0; got < n;) {
        const uint32_t want = n - got < 65536u ? n - got : 65536u;
        const s32 r = net_recv(c, to + got, (s32)want, 0);
        if (r <= 0) return 0;
        got += (uint32_t)r;
    }
    return 1;
}

// Whether a file's name stays below the folder it goes to: letters, digits and "._-/+ ", no part of it "", "." or ".."
static int name_ok(const char *name) {
    for (const char *part = name;; ++part) {
        uint32_t n = 0, dots = 0;
        for (; *part && *part != '/'; ++part, ++n) {
            const char c = *part;
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("._-+ ", c))) return 0;
            dots += c == '.';
        }
        if (!n || (dots == n && n <= 2)) return 0;
        if (!*part) return 1;
    }
}
static int file_crc(const char *path, uint32_t size, uint32_t *crc) {
    static uint8_t part[65536] __attribute__((aligned(32)));
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint32_t n = 0, sum = 0, r;
    while ((r = (uint32_t)fread(part, 1, sizeof part, f)) != 0) {
        sum = crc32_more(sum, part, r);
        n += r;
    }
    fclose(f);
    *crc = sum;
    return n == size;
}
static void net_file(s32 c, const char *spec) {
    static uint8_t part[65536] __attribute__((aligned(32)));
    char path[256], beside[264], text[40];
    char *after = NULL;
    const unsigned long n = strtoul(spec, &after, 10);
    const uint32_t crc = (uint32_t)strtoul(after, &after, 16);
    if (*after == ' ') ++after;
    if (!n || n > 256u << 20 || strlen(after) > 200 || !name_ok(after)) {
        net_send(c, "FAIL name\n", 10, 0);
        return;
    }
    if (!g_card) {
        net_send(c, "FAIL card\n", 10, 0);
        return;
    }
    snprintf(path, sizeof path, "sd:/ps2/%s", after);
    snprintf(beside, sizeof beside, "%s.crc", path);
    struct stat st;
    FILE *f = fopen(beside, "rb");
    if (f) {
        const size_t got = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        text[got] = '\0';
        if (strtoul(text, NULL, 16) == crc && stat(path, &st) == 0 && (unsigned long)st.st_size == n) {
            net_send(c, "HAVE\n", 5, 0);
            return;
        }
    }
    for (char *slash = strchr(path + 4, '/'); slash; slash = strchr(slash + 1, '/')) {
        *slash = '\0';
        mkdir(path, 0777);
        *slash = '/';
    }
    remove(beside);
    f = fopen(path, "wb");
    if (!f) {
        net_send(c, "FAIL open\n", 10, 0);
        return;
    }
    net_send(c, "SEND\n", 5, 0);
    printf("\n  %s: %lu KB", after, n >> 10);
    int whole = 1, kept = 1;
    for (unsigned long at = 0; whole && at < n;) {
        const uint32_t step = n - at < sizeof part ? (uint32_t)(n - at) : (uint32_t)sizeof part;
        whole = recv_all(c, part, step);
        if (whole && kept) kept = fwrite(part, 1, step, f) == step;  // (a full card: the bytes still have to be taken)
        at += step;
    }
    kept = fclose(f) == 0 && kept;
    uint32_t found = 0;
    if (!whole || !kept || !file_crc(path, (uint32_t)n, &found) || found != crc) {
        remove(path);
        net_send(c, "FAIL write\n", 11, 0);
        return;
    }
    f = fopen(beside, "wb");
    if (f) {
        fprintf(f, "%08x\n", (unsigned)crc);
        fclose(f);
    }
    net_send(c, "OK\n", 3, 0);
}
static char g_args[4096];
static int g_args_n = -1;
// What the PC may send after the program, before "GO" (or its close, as a PC that knows none of them does):
// "LOADER <size> <crc>": this loader's own DOL for the return area ("HAVE" when the area holds it already, else
// "SEND", the bytes, "OK"); "ARGS <size>": the program's arguments, each ended by a 0, in place of this loader's own
// (a loader started by its stub has none but --program=). "FILE <size> <crc> <name>": a file for sd:/ps2/<name> (a save state,
// a list of patches, a replay's buttons), kept with its CRC beside it: "HAVE" when it is that already. All answered "OK"/"FAIL".
static void net_extras(s32 c) {
    volatile WlReturnArea *const a = wl_return_area();
    for (;;) {
        char line[256];
        recv_line(c, line, sizeof line);
        if (!line[0] || strcmp(line, "GO") == 0) {
            if (line[0]) net_send(c, "OK\n", 3, 0);
            return;
        }
        char *after = NULL;
        if (strncmp(line, "LOADER ", 7) == 0) {
            const unsigned long n = strtoul(line + 7, &after, 10);
            const uint32_t crc = (uint32_t)strtoul(after, NULL, 16);
            if (n < sizeof(DolHeader) || n > WL_RETURN_DOL_ROOM) {
                net_send(c, "FAIL size\n", 10, 0);
                continue;
            }
            if (wl_return_area_receivers()) {  // (the receiver started this loader: every way out goes back to it)
                net_send(c, "HAVE\n", 5, 0);
                continue;
            }
            if (wl_return_area_valid() && a->dol_size == n && a->dol_crc == crc) {
                net_send(c, "HAVE\n", 5, 0);
                continue;
            }
            a->magic = 0;
            net_send(c, "SEND\n", 5, 0);
            if (!recv_all(c, (uint8_t *)WL_RETURN_DOL_AT, (uint32_t)n)) return;
            if (crc32_of((const uint8_t *)WL_RETURN_DOL_AT, (uint32_t)n) != crc) {
                net_send(c, "FAIL crc\n", 9, 0);
                continue;
            }
            a->dol_size = (uint32_t)n;
            a->dol_crc = crc;
            a->magic = WL_RETURN_MAGIC;
            DCFlushRange((void *)WL_RETURN_AT, WL_RETURN_BYTES);
            printf("\n  This loader kept for the way back (%lu KB)", n >> 10);
            net_send(c, "OK\n", 3, 0);
        } else if (strncmp(line, "FILE ", 5) == 0) {
            net_file(c, line + 5);
        } else if (strncmp(line, "ARGS ", 5) == 0) {
            const unsigned long n = strtoul(line + 5, NULL, 10);
            if (n >= sizeof g_args || !recv_all(c, (uint8_t *)g_args, (uint32_t)n)) {
                net_send(c, "FAIL args\n", 10, 0);
                return;
            }
            g_args[n] = '\0';
            g_args_n = (int)n;
            net_send(c, "OK\n", 3, 0);
        } else {
            net_send(c, "FAIL what\n", 10, 0);
            return;
        }
    }
}

// The program from the network: listens on `port`, takes "PROGRAM <size> <crc>\n", then the copy on the card or the
// bytes into `buf` (at most `room`), then net_extras. 0 and the size, or a message for fail().
static const char *net_program(int port, uint8_t *buf, uint32_t room, uint32_t *size) {
    const u32 ip = net_gethostip();
    printf("  The Wii is at %u.%u.%u.%u: waiting for the program on port %d", (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 255u, (unsigned)(ip >> 8) & 255u,
           (unsigned)ip & 255u, port);
    const s32 server = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (server < 0) return "The network has no socket for the program.";
    struct sockaddr_in at;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons((u16)port);
    at.sin_addr.s_addr = INADDR_ANY;
    // (the run before's loader had this port: it may still be closing in the network's own stack, which a return to the
    // Homebrew Channel does not restart; the port reused, and bound again for a while before giving up)
    const u32 one = 1;
    (void)net_setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    s32 bound = -1;
    for (int tries = 0; tries < 60 && (bound = net_bind(server, (struct sockaddr *)&at, sizeof at)) < 0; ++tries)
        for (int k = 0; k < 60; ++k) VIDEO_WaitVSync();
    if (bound < 0 || net_listen(server, 1) < 0) {
        net_close(server);
        printf("\n  (bind %d)", (int)bound);
        return "The program's port could not be opened.";
    }
    // (waited for in half seconds: the reset button is looked at in between. A connection that says nothing is the PC
    // asking whether the loader is there (wii_net_run.py's port_open): closed, and the wait goes on)
    s32 c = -1;
    char line[64];
    for (;;) {
        struct pollsd p = {server, 1u /* POLLIN */, 0u};
        if (g_reset) {
            net_close(server);
            back_to_hbc();
        }
        if (net_poll(&p, 1, 500) <= 0 || !(p.revents & 1u)) continue;
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;
        c = net_accept(server, (struct sockaddr *)&from, &from_len);
        if (c < 0) continue;
        recv_line(c, line, sizeof line);
        if (line[0]) break;
        net_close(c);
        c = -1;
    }
    net_close(server);
    unsigned long n = 0;
    char *after = NULL;
    if (strncmp(line, "PROGRAM ", 8) != 0 || (n = strtoul(line + 8, &after, 10)) < sizeof(DolHeader) || n > room) {
        net_send(c, "FAIL size\n", 10, 0);
        net_close(c);
        return "The program sent over the network is not one this loader can take.";
    }
    const uint32_t crc = (uint32_t)strtoul(after, NULL, 16);
    if (crc && g_card && net_copy_read(buf, (uint32_t)n, crc)) {
        printf("\n  The card has this program (%lu KB)", n >> 10);
        net_send(c, "HAVE\n", 5, 0);
        net_extras(c);
        net_close(c);
        *size = (uint32_t)n;
        return NULL;
    }
    net_send(c, "SEND\n", 5, 0);
    printf("\n  Receiving %lu KB", n >> 10);
    for (uint32_t got = 0, dots = 0; got < n;) {
        const uint32_t want = n - got < 65536u ? n - got : 65536u;
        const s32 r = net_recv(c, buf + got, (s32)want, 0);
        if (r <= 0) {
            net_close(c);
            return "The program's bytes stopped coming.";
        }
        got += (uint32_t)r;
        for (; dots < got >> 20; ++dots) printf(".");
    }
    net_send(c, "OK\n", 3, 0);
    net_extras(c);
    net_close(c);
    *size = (uint32_t)n;
    if (crc && g_card) {
        printf("\n  Keeping it on the card for the next run");
        net_copy_write(buf, (uint32_t)n, crc);
    }
    return NULL;
}

static int in(uint32_t a, uint32_t n, uint32_t lo, uint32_t hi) { return a >= lo && n <= hi - lo && a - lo <= hi - lo - n; }
static int overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) { return a < b + m && b < a + n; }

// A command line (`used` bytes at `line_at`) into a DOL's argument block, when it has one: libogc's crt0 has the
// marker '_arg' after the entry's first word and its struct __argv after that (the magic, the command line, its
// length), which the Homebrew Channel fills. `copy`: the DOL's bytes. False: no block.
static int put_args(const DolHeader *h, uint8_t *copy, uint32_t line_at, uint32_t used) {
    for (int i = 0; i < 18; ++i) {
        const uint32_t at = h->entry + 4u;
        if (!h->size[i] || at < h->addr[i] || at + 16u > h->addr[i] + h->size[i]) continue;
        uint32_t *const block = (uint32_t *)(copy + h->off[i] + (at - h->addr[i]));
        if (block[0] != 0x5F617267u) return 0;
        block[1] = 0x5F617267u;  // (ARGV_MAGIC)
        block[2] = line_at;
        block[3] = used;
        DCFlushRange(block, 16);
        return 1;
    }
    return 0;
}

// This loader's stub at 0x80001800 (the Homebrew Channel's kept first), and the copy of this loader in the area given
// its command line: "--program=net:<port>". Nothing when the area holds no loader (a PC that sent none).
static void return_install(int port) {
    volatile WlReturnArea *const a = wl_return_area();
    if (!wl_return_area_valid()) {
        printf(wl_return_area_receivers() ? "\n  An exit or a crash goes back to the receiver" : "\n  (no loader kept: an exit goes back to the Homebrew Channel)");
        return;
    }
    const uint32_t ret_n = (uint32_t)(ps2wii_ret_end - ps2wii_ret), go_n = (uint32_t)(ps2wii_go_end - ps2wii_go);
    if (ret_n + go_n > WL_RETURN_STUB_BYTES) return;
    if (!stub_is_ours()) {
        const int hbc = memcmp((const void *)(WL_RETURN_STUB + 4u), "STUBHAXX", 8) == 0;
        if (hbc) memcpy((void *)a->hbc_stub, (const void *)WL_RETURN_STUB, WL_RETURN_STUB_BYTES);
        a->hbc_saved = (uint32_t)hbc;
    }
    char *const line = (char *)WL_RETURN_LINE_AT;
    const int used = snprintf(line, WL_RETURN_LINE_BYTES, "sd:/apps/" PS2WII_APP "/boot.dol%c--program=net:%d", 0, port) + 1;
    DCFlushRange(line, WL_RETURN_LINE_BYTES);
    uint8_t *const dol = (uint8_t *)WL_RETURN_DOL_AT;
    put_args((const DolHeader *)dol, dol, WL_RETURN_LINE_AT, (uint32_t)used);
    DCFlushRange((void *)WL_RETURN_AT, WL_RETURN_BYTES);
    memcpy((void *)WL_RETURN_STUB, ps2wii_ret, ret_n);
    memcpy((void *)(WL_RETURN_STUB + ret_n), ps2wii_go, go_n);
    DCFlushRange((void *)WL_RETURN_STUB, ret_n + go_n);
    ICInvalidateRange((void *)WL_RETURN_STUB, ret_n + go_n);
    printf("\n  An exit or a crash comes back to this loader (reset: to the Homebrew Channel)");
}

int main(int argc, char **argv) {
    say_init();
    printf("\n\n  Loading...\n");
    SYS_SetResetCallback(on_reset);

    // program.dol in the folder this boot.dol was started from (the Homebrew Channel gives its path as argv[0]; from
    // wiiload, argv[0] is the first argument sent, not a path: an argv[0] that starts with "--" is an option)
    char path[512];
    const char *named = NULL;
    const int first = argc > 0 && argv && argv[0] && strncmp(argv[0], "--", 2) == 0 ? 0 : 1;
    for (int i = first; i < argc; ++i)
        if (argv[i] && strncmp(argv[i], "--program=", 10) == 0) named = argv[i] + 10;
    int net_port = 0;
    if (named && strncmp(named, "net:", 4) == 0) {
        net_port = atoi(named + 4);
        g_net_run = 1;
        if (net_port <= 0 || net_port > 65535) fail("--program=net:<port> wants a port.");
        named = NULL;
        // (MEM2's arena kept below the return area, before anything takes from it)
        if ((uintptr_t)SYS_GetArena2Hi() > WL_RETURN_AT) SYS_SetArena2Hi((void *)(uintptr_t)WL_RETURN_AT);
        // Started by its own stub (a program's exit or crash): IOS as the program left it, with its handles open, the
        // network's among them: reloaded first
        if (stub_is_ours()) {
            printf("  Back from a run: reloading IOS %d\n", (int)IOS_GetVersion());
            IOS_ReloadIOS(IOS_GetVersion());
        }
        // (before the buffer is placed: net_init takes its heap from MEM2's arena's start). Never given up on: the
        // Homebrew Channel's own start gives up, and the console is then out of reach; IOS reloaded every tenth failure
        printf("  Starting the network");
        s32 r = -1;
        for (int tries = 1;; ++tries) {
            while ((r = net_init()) == -EAGAIN) {
                if (g_reset) back_to_hbc();
                VIDEO_WaitVSync();
            }
            if (r >= 0) break;
            printf(" (%d)", (int)r);
            net_deinit();
            if (tries % 10 == 0) {
                printf(" [IOS reloaded]");
                IOS_ReloadIOS(IOS_GetVersion());
            }
            for (int k = 0; k < 60; ++k) {
                if (g_reset) back_to_hbc();
                VIDEO_WaitVSync();
            }
        }
        printf("\n");
    }
    // (the card after the network: a run sent over the network goes on without it, and the program says what it misses
    // over the network, which a message here would not)
    g_card = fatInitDefault();
    if (!g_card) {
        if (!net_port) fail("The SD card could not be read.");
        printf("  (no SD card: the program comes over the network and is not kept)\n");
    }
    if (net_port) {
        strcpy(path, "sd:/apps/" PS2WII_APP "/program.dol");  // (its name for the program's argv[0])
    } else if (named && strlen(named) < sizeof path) {
        strcpy(path, named);
    } else if (first == 1 && argc > 0 && argv && argv[0] && strrchr(argv[0], '/') && strlen(argv[0]) < sizeof path - 16) {
        strcpy(path, argv[0]);
        strcpy(strrchr(path, '/'), "/program.dol");
    } else {
        strcpy(path, "sd:/apps/" PS2WII_APP "/program.dol");
    }
    // into MEM2, from its arena's start
    uint8_t *const buf = (uint8_t *)(((uintptr_t)SYS_GetArena2Lo() + 31u) & ~(uintptr_t)31u);
    const uint32_t room = (uint32_t)((uintptr_t)SYS_GetArena2Hi() - (uintptr_t)buf);
    long size = 0;
    if (net_port) {
        uint32_t got = 0;
        const char *why = net_program(net_port, buf, room, &got);
        if (why) fail(why);
        size = (long)got;
        net_deinit();
    } else {
        FILE *f = fopen(path, "rb");
        if (!f) fail("program.dol is missing beside boot.dol.");
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size < (long)sizeof(DolHeader) || (unsigned long)size > room) fail("program.dol does not fit in memory.");
        for (long at = 0; at < size;) {
            const long n = size - at < (1L << 20) ? size - at : (1L << 20);
            if (fread(buf + at, 1, (size_t)n, f) != (size_t)n) fail("program.dol could not be read.");
            at += n;
            printf(".");
        }
        fclose(f);
    }

    // every section where memory is, clear of the copy in MEM2, of the low memory (the reload stub) and of go.S
    const DolHeader *const h = (const DolHeader *)buf;
    const uint32_t copy_at = (uint32_t)(uintptr_t)buf, copy_n = (uint32_t)size;
    for (int i = 0; i < 19; ++i) {
        const uint32_t a = i < 18 ? h->addr[i] : h->bss_addr, n = i < 18 ? h->size[i] : h->bss_size;
        if (!n) continue;
        if (i < 18 && (h->off[i] > (uint32_t)size || n > (uint32_t)size - h->off[i])) fail("program.dol is cut short.");
        if (!(in(a, n, 0x80003400u, ARGS_AT) || in(a, n, 0x90000000u, 0x93400000u)) || overlap(a, n, copy_at, copy_n) || overlap(a, n, GO_AT, GO_ROOM) ||
            (net_port && overlap(a, n, WL_RETURN_AT, WL_RETURN_BYTES)))
            fail("program.dol has a section where this loader cannot put it.");
    }
    // the command line: the program's path, then its arguments (the ones the PC sent, else this loader's own but
    // --program=), each ended by a 0, into the program's argument block when it has one
    {
        char *const line = (char *)ARGS_AT;
        uint32_t used = 0, count = 0;
        const uint32_t path_n = (uint32_t)strlen(path) + 1u;
        memcpy(line, path, path_n);
        used = path_n;
        count = 1;
        if (g_args_n >= 0) {
            for (int at = 0; at < g_args_n;) {
                const uint32_t n = (uint32_t)strlen(g_args + at) + 1u;
                if (used + n > ARGS_ROOM / 2) break;
                memcpy(line + used, g_args + at, n);
                used += n;
                at += (int)n;
                ++count;
            }
        } else {
            for (int i = first; i < argc; ++i) {
                const char *a = argv[i];
                if (!a || strncmp(a, "--program=", 10) == 0) continue;
                const uint32_t n = (uint32_t)strlen(a) + 1u;
                if (used + n > ARGS_ROOM / 2) break;
                memcpy(line + used, a, n);
                used += n;
                ++count;
            }
        }
        DCFlushRange(line, used);
        if (put_args(h, buf, ARGS_AT, used)) printf(" %u argument(s)", (unsigned)count);
    }
    const uint32_t go_n = (uint32_t)(ps2wii_go_end - ps2wii_go);
    if (go_n > GO_ROOM) fail("the loader's own code does not fit.");
    if (net_port) return_install(net_port);

    printf("\n");
    VIDEO_SetBlack(true);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    VIDEO_WaitVSync();
    memcpy((void *)GO_AT, ps2wii_go, go_n);
    DCFlushRange((void *)GO_AT, go_n);
    ICInvalidateRange((void *)GO_AT, go_n);
    DCFlushRange(buf, copy_n);
    SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
    (void)IRQ_Disable();
    ((void (*)(const DolHeader *, const uint8_t *))GO_AT)(h, buf);
    return 0;
}
