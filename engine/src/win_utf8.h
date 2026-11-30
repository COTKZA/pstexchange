#ifndef PSTSTREAM_WIN_UTF8_H
#define PSTSTREAM_WIN_UTF8_H

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline wchar_t *pst_utf8_to_wide(const char *s) {
    if (!s) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, wlen);
    return w;
}

static inline char *pst_wide_to_utf8(const wchar_t *w) {
    if (!w) return NULL;
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (len <= 0) return NULL;
    char *s = (char *)malloc((size_t)len);
    if (!s) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, len, NULL, NULL);
    return s;
}

static inline FILE *pst_utf8_fopen(const char *path, const char *mode) {
    wchar_t *wpath = pst_utf8_to_wide(path);
    wchar_t *wmode = pst_utf8_to_wide(mode);
    FILE *fp = NULL;
    if (wpath && wmode) {
        fp = _wfopen(wpath, wmode);
    }
    free(wpath);
    free(wmode);
    return fp;
}

static inline int pst_utf8_rename_atomic(const char *src, const char *dst) {
    wchar_t *wsrc = pst_utf8_to_wide(src);
    wchar_t *wdst = pst_utf8_to_wide(dst);
    int rc = -1;
    if (wsrc && wdst) {
        if (MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            rc = 0;
        }
    }
    free(wsrc);
    free(wdst);
    return rc;
}

static inline int pst_utf8_remove(const char *path) {
    wchar_t *wpath = pst_utf8_to_wide(path);
    int rc = -1;
    if (wpath) {
        rc = _wremove(wpath);
        free(wpath);
    }
    return rc;
}

static inline int pst_utf8_mkdir_one(const char *dir) {
    wchar_t *wdir = pst_utf8_to_wide(dir);
    if (!wdir) return -1;
    BOOL ok = CreateDirectoryW(wdir, NULL);
    DWORD err = ok ? 0 : GetLastError();
    free(wdir);
    return (ok || err == ERROR_ALREADY_EXISTS) ? 0 : -1;
}

static inline uint64_t pst_utf8_file_size(const char *path) {
    wchar_t *wpath = pst_utf8_to_wide(path);
    if (!wpath) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    uint64_t sz = 0;
    if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
        sz = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    }
    free(wpath);
    return sz;
}

#ifdef __cplusplus
}
#endif

#else /* POSIX */

#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline FILE *pst_utf8_fopen(const char *path, const char *mode) {
    return fopen(path, mode);
}

static inline int pst_utf8_rename_atomic(const char *src, const char *dst) {
    return rename(src, dst);
}

static inline int pst_utf8_remove(const char *path) {
    return remove(path);
}

static inline int pst_utf8_mkdir_one(const char *dir) {
    if (mkdir(dir, 0755) == 0 || errno == EEXIST) return 0;
    return -1;
}

static inline uint64_t pst_utf8_file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) return (uint64_t)st.st_size;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

static inline int pst_utf8_mkdir_p(const char *path) {
    if (!path || !*path) return -1;
    size_t len = strlen(path);
    char *buf = (char *)malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, path, len + 1);

    for (size_t i = 1; i < len; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
            /* Skip drive root like C:\ */
            if (i == 2 && buf[1] == ':') continue;
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0] != '\0') {
                pst_utf8_mkdir_one(buf);
            }
            buf[i] = saved;
        }
    }
    int rc = pst_utf8_mkdir_one(buf);
    free(buf);
    return rc;
}

#endif /* PSTSTREAM_WIN_UTF8_H */
