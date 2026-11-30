#ifndef PSTSTREAM_MEMBUF_H
#define PSTSTREAM_MEMBUF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    int      oom;
} MemBuf;

void mb_init(MemBuf *mb, size_t initial_cap);
void mb_free(MemBuf *mb);
void mb_reset(MemBuf *mb);
int  mb_reserve(MemBuf *mb, size_t extra);
void mb_write(MemBuf *mb, const void *src, size_t n);
void mb_puts(MemBuf *mb, const char *s);
void mb_putc(MemBuf *mb, char c);
void mb_printf(MemBuf *mb, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
;

/* Fast 57-byte-per-line block Base64 encoder (76 chars + '\n' per line, RFC 2045). */
void mb_append_base64(MemBuf *mb, const uint8_t *src, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PSTSTREAM_MEMBUF_H */
