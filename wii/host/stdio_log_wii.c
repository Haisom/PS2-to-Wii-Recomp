// SPDX-License-Identifier: MIT
// stdout and stderr into the log: the runtime reports with printf and fprintf(stderr), which go
// nowhere on the console. Each line becomes one log line, tagged "ps2" (stdout) or "ps2err"
// (stderr). A write made while a line is being logged (the platform's sink prints to stdout in
// debug builds) is dropped, so the two never loop.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>

#include "host/runner_wii.h"
#include "wl/platform/platform.h"

#define LINE_MAX_BYTES 400u

typedef struct {
    char line[LINE_MAX_BYTES + 1];
    size_t used;
    const char *tag;
    WlLogLevel level;
} StdLine;

static StdLine g_out = {.tag = "ps2", .level = WL_LOG_LEVEL_INFO};
static StdLine g_err = {.tag = "ps2err", .level = WL_LOG_LEVEL_WARN};
static volatile bool g_inside;

static void emit(StdLine *s) {
    s->line[s->used] = '\0';
    g_inside = true;
    wl_log_write(s->level, s->tag, "%s", s->line);
    g_inside = false;
    s->used = 0;
}

static ssize_t write_lines(StdLine *s, const char *ptr, size_t len) {
    if (g_inside) {
        return (ssize_t)len;
    }
    for (size_t i = 0; i < len; i++) {
        char c = ptr[i];
        if (c == '\n') {
            emit(s);
        } else if (c != '\r') {
            s->line[s->used++] = c;
            if (s->used == LINE_MAX_BYTES) {
                emit(s);
            }
        }
    }
    return (ssize_t)len;
}

static ssize_t out_write(struct _reent *r, void *fd, const char *ptr, size_t len) {
    (void)r;
    (void)fd;
    return write_lines(&g_out, ptr, len);
}

static ssize_t err_write(struct _reent *r, void *fd, const char *ptr, size_t len) {
    (void)r;
    (void)fd;
    return write_lines(&g_err, ptr, len);
}

static const devoptab_t g_out_tab = {.name = "ps2out", .write_r = out_write};
static const devoptab_t g_err_tab = {.name = "ps2err", .write_r = err_write};

void wl_ps2_stdio_to_log(void) {
    devoptab_list[STD_OUT] = &g_out_tab;
    devoptab_list[STD_ERR] = &g_err_tab;
    setvbuf(stdout, NULL, _IOLBF, 0); // (newlib buffers a stream that is not a terminal whole)
    setvbuf(stderr, NULL, _IONBF, 0);
}
