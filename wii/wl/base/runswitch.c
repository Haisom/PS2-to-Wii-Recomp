// SPDX-License-Identifier: MIT
#include "wl/base/runswitch.h"

#include <string.h>

// a switch: a flag of its own, or a bit of a word of flags (`word` then, `flag` NULL)
static struct {
    char name[WL_RUNSWITCH_NAME_MAX];
    volatile bool *flag;
    volatile unsigned *word;
    unsigned bit;
} g_switches[WL_RUNSWITCH_MAX];
static size_t g_count;

static int find(const char *name) {
    if (name == NULL) {
        return -1;
    }
    for (size_t i = 0; i < g_count; i++) {
        if (strcmp(g_switches[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static WlResult add(const char *name, volatile bool *flag, volatile unsigned *word, unsigned bit) {
    size_t len;
    int known;

    if (name == NULL || (flag == NULL && (word == NULL || bit == 0u))) {
        return WL_ERR_ARG;
    }
    len = strlen(name);
    if (len == 0 || len >= WL_RUNSWITCH_NAME_MAX) {
        return WL_ERR_ARG;
    }
    known = find(name);
    if (known < 0) {
        if (g_count == WL_RUNSWITCH_MAX) {
            return WL_ERR_LIMIT;
        }
        known = (int)g_count++;
        memcpy(g_switches[known].name, name, len + 1u);
    }
    g_switches[known].flag = flag;
    g_switches[known].word = word;
    g_switches[known].bit = bit;
    return WL_OK;
}

WlResult wl_runswitch_register(const char *name, volatile bool *flag) {
    return add(name, flag, NULL, 0u);
}

WlResult wl_runswitch_register_bit(const char *name, volatile unsigned *word, unsigned bit) {
    return add(name, NULL, word, bit);
}

WlResult wl_runswitch_forget(const volatile void *flag) {
    WlResult r = WL_ERR_NOT_FOUND;

    for (size_t i = 0; flag != NULL && i < g_count;) {
        if ((const volatile void *)g_switches[i].flag == flag || (const volatile void *)g_switches[i].word == flag) {
            memmove(&g_switches[i], &g_switches[i + 1u], (g_count - i - 1u) * sizeof g_switches[0]);
            g_count--;
            memset(&g_switches[g_count], 0, sizeof g_switches[0]);
            r = WL_OK;
        } else {
            i++;
        }
    }
    return r;
}

WlResult wl_runswitch_set(const char *name, bool on) {
    int i = find(name);

    if (i < 0) {
        return WL_ERR_NOT_FOUND;
    }
    if (g_switches[i].flag != NULL) {
        *g_switches[i].flag = on;
    } else if (on) {
        *g_switches[i].word = *g_switches[i].word | g_switches[i].bit; // (one writer: the play harness)
    } else {
        *g_switches[i].word = *g_switches[i].word & ~g_switches[i].bit;
    }
    return WL_OK;
}

WlResult wl_runswitch_get(const char *name, bool *on) {
    int i = find(name);

    if (i < 0 || on == NULL) {
        return i < 0 ? WL_ERR_NOT_FOUND : WL_ERR_ARG;
    }
    *on = g_switches[i].flag != NULL ? *g_switches[i].flag : (*g_switches[i].word & g_switches[i].bit) != 0u;
    return WL_OK;
}

size_t wl_runswitch_names(char *out, size_t cap) {
    size_t at = 0;

    if (out != NULL && cap > 0) {
        out[0] = '\0';
        for (size_t i = 0; i < g_count; i++) {
            size_t len = strlen(g_switches[i].name), sep = at > 0 ? 1u : 0u;

            if (at + sep + len + 1u > cap) {
                break;
            }
            if (sep) {
                out[at++] = ' ';
            }
            memcpy(out + at, g_switches[i].name, len + 1u);
            at += len;
        }
    }
    return g_count;
}

void wl_runswitch_reset(void) {
    memset(g_switches, 0, sizeof g_switches);
    g_count = 0;
}
