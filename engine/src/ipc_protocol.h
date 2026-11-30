#ifndef PSTSTREAM_IPC_PROTOCOL_H
#define PSTSTREAM_IPC_PROTOCOL_H

#include <stdint.h>

#define PST_FRAME_MAGIC    0x50535431u /* 'PST1' */
#define PST_TASK_SENTINEL  0xFFFFFFFFu

enum PstFrameStatus {
    PST_FRAME_OK      = 0,
    PST_FRAME_SKIPPED = 1,
    PST_FRAME_ERROR   = 2
};

#pragma pack(push, 1)

/* Sent from Coordinator -> Worker over binary stdin pipe. */
typedef struct {
    uint32_t seq_id;        /* PST_TASK_SENTINEL marks EOF */
    uint64_t d_id;          /* libpst descriptor ID */
    uint16_t base_path_len; /* bytes of folder/seq base path (without extension) */
} PstTaskHeader;

/* Sent from Worker -> Coordinator over binary stdout pipe. */
typedef struct {
    uint32_t magic;      /* PST_FRAME_MAGIC */
    uint8_t  status;     /* enum PstFrameStatus */
    uint8_t  reserved;
    uint16_t method;     /* 0 = ZIP_STORED, 8 = ZIP_DEFLATED */
    uint32_t seq_id;
    int64_t  mtime;      /* Unix seconds */
    uint32_t crc32;      /* IEEE CRC-32 of uncompressed bytes */
    uint64_t orig_size;  /* Uncompressed byte size */
    uint64_t comp_size;  /* Compressed payload byte size */
    uint16_t path_len;   /* Length of UTF-8 arcname following header */
} PstFrameHeader;

#pragma pack(pop)

#endif /* PSTSTREAM_IPC_PROTOCOL_H */
