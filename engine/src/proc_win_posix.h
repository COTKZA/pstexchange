#ifndef PSTSTREAM_PROC_WIN_POSIX_H
#define PSTSTREAM_PROC_WIN_POSIX_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
using IpcReadHandle  = HANDLE;
using IpcWriteHandle = HANDLE;
inline const IpcReadHandle  kInvalidReadHandle  = INVALID_HANDLE_VALUE;
inline const IpcWriteHandle kInvalidWriteHandle = INVALID_HANDLE_VALUE;
#else
#include <sys/types.h>
using IpcReadHandle  = int;
using IpcWriteHandle = int;
constexpr IpcReadHandle  kInvalidReadHandle  = -1;
constexpr IpcWriteHandle kInvalidWriteHandle = -1;
#endif

struct WorkerProc {
#ifdef _WIN32
    HANDLE process_handle = nullptr;
    DWORD  pid = 0;
#else
    pid_t  pid = -1;
#endif
    IpcWriteHandle stdin_write = kInvalidWriteHandle;
    IpcReadHandle  stdout_read = kInvalidReadHandle;
};

/* Spawn another instance of the current executable with the given UTF-8 arguments. */
bool spawn_self_worker(const std::vector<std::string> &args, WorkerProc &out, std::string &err_out);

/* Close parent's write end of worker stdin (signals EOF to worker). */
void close_write_handle(IpcWriteHandle &h);
void close_read_handle(IpcReadHandle &h);

/* Wait for worker exit and return exit code (0 on success). */
int wait_worker(WorkerProc &w);
void kill_worker(WorkerProc &w);

/* Exact binary pipe I/O (handles short reads/writes and EINTR). Returns true on exact n bytes. */
bool ipc_read_exact(IpcReadHandle h, void *buf, size_t n);
bool ipc_write_exact(IpcWriteHandle h, const void *buf, size_t n);

/*
 * Called at the very start of --worker mode:
 * Captures raw stdin/stdout OS handles for binary IPC and redirects CRT stdout (fd 1)
 * to NUL / /dev/null so any printf() / WARN() inside libpst cannot corrupt binary frames.
 */
bool detach_worker_ipc_handles(IpcReadHandle &in_h, IpcWriteHandle &out_h);

/* Get logical CPU count. */
int get_cpu_count();

#endif /* PSTSTREAM_PROC_WIN_POSIX_H */
