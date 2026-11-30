/* Force-included when compiling libpst.c on Windows so fopen() supports UTF-8 paths (e.g. Thai folders). */
#ifndef PSTSTREAM_LIBPST_WIN_SHIM_H
#define PSTSTREAM_LIBPST_WIN_SHIM_H

#ifdef _WIN32
#include "win_utf8.h"
#define fopen(p, m) pst_utf8_fopen((p), (m))
#endif

#endif /* PSTSTREAM_LIBPST_WIN_SHIM_H */
