#ifndef PSTSTREAM_EML_WRITER_H
#define PSTSTREAM_EML_WRITER_H

#include <stdint.h>
#include "libpst.h"
#include "membuf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int save_rtf_body;  /* 1 = attach compressed RTF as rtf-body.rtf (matches readpst default) */
    int prefer_utf8;    /* 1 = keep UTF-8 body instead of converting to legacy charset */
} EmlWriterOpts;

/*
 * Render a parsed pst_item into an in-memory buffer (matching `readpst -e` output):
 *  - Email (NOTE/SCHEDULE/REPORT) -> ".eml"
 *  - Contact                      -> ".vcf"
 *  - Journal / Appointment        -> ".ics"
 *
 * Returns 1 if rendered (mb->len > 0), 0 if item should be skipped.
 */
int eml_render_item(MemBuf *mb,
                    pst_item *item,
                    pst_file *pst,
                    const EmlWriterOpts *opts,
                    const char **out_ext,
                    int64_t *out_mtime);

#ifdef __cplusplus
}
#endif

#endif /* PSTSTREAM_EML_WRITER_H */
