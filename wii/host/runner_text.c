// SPDX-License-Identifier: MIT
#include "host/runner_text.h"

#include <string.h>

static int is_blank(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

WlResult wl_ps2_split_args(const char *text, size_t size, char *buf, size_t buf_size, char **argv,
                           uint32_t max_args, uint32_t *out_count) {
    if (text == NULL || buf == NULL || argv == NULL || out_count == NULL) {
        return WL_ERR_ARG;
    }
    *out_count = 0;
    size_t at = 0, used = 0;
    uint32_t count = 0;
    int line_start = 1;
    while (at < size) {
        char c = text[at];
        if (c == '\0') {
            return WL_ERR_FORMAT;
        }
        if (is_blank(c)) {
            line_start = line_start || c == '\n';
            at++;
            continue;
        }
        if (line_start && c == '#') {
            while (at < size && text[at] != '\n') {
                at++;
            }
            continue;
        }
        line_start = 0;
        if (count == max_args) {
            return WL_ERR_LIMIT;
        }
        char *arg = buf + used;
        int quoted = 0;
        while (at < size && (quoted || !is_blank(text[at]))) {
            c = text[at++];
            if (c == '\0' || (quoted && c == '\n')) {
                return WL_ERR_FORMAT;
            }
            if (c == '"') {
                quoted = !quoted;
                continue;
            }
            if (used + 1 >= buf_size) {
                return WL_ERR_LIMIT;
            }
            buf[used++] = c;
        }
        if (quoted) {
            return WL_ERR_FORMAT;
        }
        if (used >= buf_size) {
            return WL_ERR_LIMIT;
        }
        buf[used++] = '\0';
        argv[count++] = arg;
    }
    *out_count = count;
    return WL_OK;
}

static WlResult copy_out(const char *from, size_t n, char *out, size_t out_size) {
    if (n + 1 > out_size) {
        return WL_ERR_LIMIT;
    }
    memcpy(out, from, n);
    out[n] = '\0';
    return WL_OK;
}

static bool is_boot2(const char *word) {
    for (int i = 0; i < 4; i++) {
        if ((word[i] & ~0x20) != "BOOT"[i]) {
            return false;
        }
    }
    return word[4] == '2';
}

WlResult wl_ps2_cnf_boot2(const char *cnf, size_t size, char *out, size_t out_size, char *boot, size_t boot_size) {
    if (cnf == NULL || out == NULL || boot == NULL) {
        return WL_ERR_ARG;
    }
    // (as the converter and the runtime read it: a byte order mark passed over, a line ended by either character, the
    // name in any case)
    size_t at = size >= 3 && memcmp(cnf, "\xEF\xBB\xBF", 3) == 0 ? 3u : 0u;
    while (at < size) {
        size_t end = at;
        while (end < size && cnf[end] != '\n' && cnf[end] != '\r') {
            end++;
        }
        size_t k = at;
        while (k < end && (cnf[k] == ' ' || cnf[k] == '\t')) {
            k++;
        }
        if (end - k >= 5 && is_boot2(cnf + k)) {
            k += 5;
            while (k < end && (cnf[k] == ' ' || cnf[k] == '\t')) {
                k++;
            }
            if (k == end || cnf[k] != '=') {
                at = end + 1;
                continue;
            }
            k++;
            while (k < end && (cnf[k] == ' ' || cnf[k] == '\t')) {
                k++;
            }
            size_t vend = end;
            while (vend > k && (cnf[vend - 1] == ' ' || cnf[vend - 1] == '\t')) {
                vend--;
            }
            for (size_t i = k; i < vend; i++) {
                unsigned char ch = (unsigned char)cnf[i];
                if (ch < 0x20u || ch > 0x7Eu) {
                    return WL_ERR_FORMAT;
                }
            }
            // the program: after the device's colon and any leading backslashes, up to the ';' of
            // the ISO 9660 version
            size_t name = k;
            for (size_t i = k; i < vend; i++) {
                if (cnf[i] == ':') {
                    name = i + 1;
                    break;
                }
            }
            while (name < vend && (cnf[name] == '\\' || cnf[name] == '/')) {
                name++;
            }
            size_t name_end = name;
            while (name_end < vend && cnf[name_end] != ';') {
                name_end++;
            }
            if (name_end == name) {
                return WL_ERR_FORMAT;
            }
            WlResult r = copy_out(cnf + name, name_end - name, out, out_size);
            if (r != WL_OK) {
                return r;
            }
            return copy_out(cnf + k, vend - k, boot, boot_size);
        }
        at = end + 1;
    }
    return WL_ERR_NOT_FOUND;
}
