#include "membuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB_DEFAULT_CAP (256 * 1024)
#define MB_SHRINK_THRESHOLD (16 * 1024 * 1024)

void mb_init(MemBuf *mb, size_t initial_cap) {
    mb->len = 0;
    mb->oom = 0;
    if (initial_cap == 0) initial_cap = MB_DEFAULT_CAP;
    mb->data = (uint8_t *)malloc(initial_cap);
    if (!mb->data) {
        mb->cap = 0;
        mb->oom = 1;
    } else {
        mb->cap = initial_cap;
    }
}

void mb_free(MemBuf *mb) {
    free(mb->data);
    mb->data = NULL;
    mb->len = 0;
    mb->cap = 0;
    mb->oom = 0;
}

void mb_reset(MemBuf *mb) {
    mb->len = 0;
    mb->oom = 0;
    /* Release huge spike buffers back to the OS after processing a giant attachment email. */
    if (mb->cap > MB_SHRINK_THRESHOLD) {
        uint8_t *p = (uint8_t *)realloc(mb->data, MB_DEFAULT_CAP);
        if (p) {
            mb->data = p;
            mb->cap = MB_DEFAULT_CAP;
        }
    }
}

int mb_reserve(MemBuf *mb, size_t extra) {
    if (mb->oom) return 0;
    if (extra > SIZE_MAX - mb->len) {
        mb->oom = 1;
        return 0;
    }
    size_t need = mb->len + extra;
    if (need <= mb->cap) return 1;

    size_t new_cap = mb->cap ? mb->cap : MB_DEFAULT_CAP;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = need;
            break;
        }
        new_cap *= 2;
    }
    uint8_t *p = (uint8_t *)realloc(mb->data, new_cap);
    if (!p) {
        mb->oom = 1;
        return 0;
    }
    mb->data = p;
    mb->cap = new_cap;
    return 1;
}

void mb_write(MemBuf *mb, const void *src, size_t n) {
    if (!src || n == 0 || mb->oom) return;
    if (!mb_reserve(mb, n)) return;
    memcpy(mb->data + mb->len, src, n);
    mb->len += n;
}

void mb_puts(MemBuf *mb, const char *s) {
    if (!s || mb->oom) return;
    mb_write(mb, s, strlen(s));
}

void mb_putc(MemBuf *mb, char c) {
    if (mb->oom) return;
    if (!mb_reserve(mb, 1)) return;
    mb->data[mb->len++] = (uint8_t)c;
}

void mb_printf(MemBuf *mb, const char *fmt, ...) {
    if (mb->oom || !fmt) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);

    size_t avail = (mb->cap > mb->len) ? (mb->cap - mb->len) : 0;
    int needed = vsnprintf((char *)(mb->data ? mb->data + mb->len : NULL), avail, fmt, ap);
    va_end(ap);

    if (needed < 0) {
        va_end(ap2);
        return;
    }
    if ((size_t)needed < avail) {
        mb->len += (size_t)needed;
        va_end(ap2);
        return;
    }
    if (!mb_reserve(mb, (size_t)needed + 1)) {
        va_end(ap2);
        return;
    }
    vsnprintf((char *)(mb->data + mb->len), (size_t)needed + 1, fmt, ap2);
    va_end(ap2);
    mb->len += (size_t)needed;
}

static const char B64_TABLE[65] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void mb_append_base64(MemBuf *mb, const uint8_t *src, size_t len) {
    if (!src || len == 0 || mb->oom) return;

    /* 57 input bytes -> 76 base64 chars + 1 '\n'. Reserve exact upper bound once. */
    size_t out_est = ((len + 2) / 3) * 4 + (len / 57) + 4;
    if (!mb_reserve(mb, out_est)) return;

    uint8_t *dst = mb->data + mb->len;
    const uint8_t *p = src;
    size_t rem = len;

    /* Fast path: full 57-byte lines (19 triples -> 76 chars + '\n') with zero per-char branches */
    while (rem >= 57) {
        for (int i = 0; i < 19; ++i) {
            uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
            dst[0] = (uint8_t)B64_TABLE[(v >> 18) & 0x3F];
            dst[1] = (uint8_t)B64_TABLE[(v >> 12) & 0x3F];
            dst[2] = (uint8_t)B64_TABLE[(v >> 6) & 0x3F];
            dst[3] = (uint8_t)B64_TABLE[v & 0x3F];
            p += 3;
            dst += 4;
        }
        *dst++ = '\n';
        rem -= 57;
    }

    /* Final partial line (< 57 bytes) */
    while (rem >= 3) {
        uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        dst[0] = (uint8_t)B64_TABLE[(v >> 18) & 0x3F];
        dst[1] = (uint8_t)B64_TABLE[(v >> 12) & 0x3F];
        dst[2] = (uint8_t)B64_TABLE[(v >> 6) & 0x3F];
        dst[3] = (uint8_t)B64_TABLE[v & 0x3F];
        p += 3;
        dst += 4;
        rem -= 3;
    }
    if (rem == 2) {
        uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8);
        dst[0] = (uint8_t)B64_TABLE[(v >> 18) & 0x3F];
        dst[1] = (uint8_t)B64_TABLE[(v >> 12) & 0x3F];
        dst[2] = (uint8_t)B64_TABLE[(v >> 6) & 0x3F];
        dst[3] = '=';
        dst += 4;
    } else if (rem == 1) {
        uint32_t v = ((uint32_t)p[0] << 16);
        dst[0] = (uint8_t)B64_TABLE[(v >> 18) & 0x3F];
        dst[1] = (uint8_t)B64_TABLE[(v >> 12) & 0x3F];
        dst[2] = '=';
        dst[3] = '=';
        dst += 4;
    }

    mb->len = (size_t)(dst - mb->data);
}
