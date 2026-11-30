#include "proc_win_posix.h"
#include "win_utf8.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>

namespace {

std::wstring quote_win_arg(const std::wstring &arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            backslashes++;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring utf8_to_wstring(const std::string &s) {
    wchar_t *w = pst_utf8_to_wide(s.c_str());
    if (!w) return {};
    std::wstring res(w);
    free(w);
    return res;
}

} /* namespace */

bool spawn_self_worker(const std::vector<std::string> &args, WorkerProc &out, std::string &err_out) {
    wchar_t exe_path[32768];
    DWORD len = GetModuleFileNameW(nullptr, exe_path, 32768);
    if (len == 0 || len >= 32768) {
        err_out = "GetModuleFileNameW failed";
        return false;
    }

    SECURITY_ATTRIBUTES sa {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE child_in_r = nullptr, child_in_w = nullptr;
    HANDLE child_out_r = nullptr, child_out_w = nullptr;
    constexpr DWORD kPipeBuf = 1024 * 1024; /* 1 MB pipe buffer for high throughput */

    if (!CreatePipe(&child_in_r, &child_in_w, &sa, kPipeBuf) ||
        !CreatePipe(&child_out_r, &child_out_w, &sa, kPipeBuf)) {
        err_out = "CreatePipe failed";
        if (child_in_r) CloseHandle(child_in_r);
        if (child_in_w) CloseHandle(child_in_w);
        if (child_out_r) CloseHandle(child_out_r);
        if (child_out_w) CloseHandle(child_out_w);
        return false;
    }

    /* Parent ends must NOT be inherited by child processes! */
    SetHandleInformation(child_in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(child_out_r, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_err = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::wstring cmdline = quote_win_arg(exe_path);
    for (const auto &a : args) {
        cmdline.push_back(L' ');
        cmdline += quote_win_arg(utf8_to_wstring(a));
    }
    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');

    STARTUPINFOW si {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput  = child_in_r;
    si.hStdOutput = child_out_w;
    si.hStdError  = (nul_err != INVALID_HANDLE_VALUE) ? nul_err : GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi {};
    BOOL ok = CreateProcessW(
        exe_path,
        cmd_mut.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);

    CloseHandle(child_in_r);
    CloseHandle(child_out_w);
    if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);

    if (!ok) {
        CloseHandle(child_in_w);
        CloseHandle(child_out_r);
        err_out = "CreateProcessW failed with error " + std::to_string(GetLastError());
        return false;
    }

    CloseHandle(pi.hThread);
    out.process_handle = pi.hProcess;
    out.pid = pi.dwProcessId;
    out.stdin_write = child_in_w;
    out.stdout_read = child_out_r;
    return true;
}

void close_write_handle(IpcWriteHandle &h) {
    if (h != kInvalidWriteHandle && h != nullptr) {
        CloseHandle(h);
        h = kInvalidWriteHandle;
    }
}

void close_read_handle(IpcReadHandle &h) {
    if (h != kInvalidReadHandle && h != nullptr) {
        CloseHandle(h);
        h = kInvalidReadHandle;
    }
}

int wait_worker(WorkerProc &w) {
    if (!w.process_handle) return -1;
    WaitForSingleObject(w.process_handle, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(w.process_handle, &code);
    CloseHandle(w.process_handle);
    w.process_handle = nullptr;
    close_write_handle(w.stdin_write);
    close_read_handle(w.stdout_read);
    return static_cast<int>(code);
}

void kill_worker(WorkerProc &w) {
    if (w.process_handle) {
        TerminateProcess(w.process_handle, 1);
        WaitForSingleObject(w.process_handle, 3000);
        CloseHandle(w.process_handle);
        w.process_handle = nullptr;
    }
    close_write_handle(w.stdin_write);
    close_read_handle(w.stdout_read);
}

bool ipc_read_exact(IpcReadHandle h, void *buf, size_t n) {
    uint8_t *p = static_cast<uint8_t *>(buf);
    size_t rem = n;
    while (rem > 0) {
        DWORD chunk = (rem > 0x40000000u) ? 0x40000000u : static_cast<DWORD>(rem);
        DWORD got = 0;
        if (!ReadFile(h, p, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        p += got;
        rem -= got;
    }
    return true;
}

bool ipc_write_exact(IpcWriteHandle h, const void *buf, size_t n) {
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    size_t rem = n;
    while (rem > 0) {
        DWORD chunk = (rem > 0x40000000u) ? 0x40000000u : static_cast<DWORD>(rem);
        DWORD wrote = 0;
        if (!WriteFile(h, p, chunk, &wrote, nullptr) || wrote == 0) {
            return false;
        }
        p += wrote;
        rem -= wrote;
    }
    return true;
}

bool detach_worker_ipc_handles(IpcReadHandle &in_h, IpcWriteHandle &out_h) {
    HANDLE orig_in  = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE orig_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (orig_in == INVALID_HANDLE_VALUE || orig_out == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE cur = GetCurrentProcess();
    if (!DuplicateHandle(cur, orig_in, cur, &in_h, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return false;
    }
    if (!DuplicateHandle(cur, orig_out, cur, &out_h, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(in_h);
        return false;
    }
    /* Redirect CRT stdout (fd 1) to NUL so libpst printf/WARN cannot corrupt binary pipe. */
    fflush(stdout);
    int nul_fd = _open("NUL", _O_WRONLY);
    if (nul_fd >= 0) {
        _dup2(nul_fd, 1);
        _close(nul_fd);
    }
    return true;
}

int get_cpu_count() {
    SYSTEM_INFO si {};
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? static_cast<int>(si.dwNumberOfProcessors) : 4;
}

#else /* POSIX / Linux */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

bool spawn_self_worker(const std::vector<std::string> &args, WorkerProc &out, std::string &err_out) {
    char exe_path[4096];
    ssize_t len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (len <= 0) {
        err_out = "readlink(/proc/self/exe) failed";
        return false;
    }
    exe_path[len] = '\0';

    int in_pipe[2]  = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
        err_out = "pipe() failed";
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return false;
    }

#ifdef F_SETPIPE_SZ
    /* Best-effort enlarge pipe buffers to 1 MB for smooth streaming */
    (void)fcntl(in_pipe[1], F_SETPIPE_SZ, 1024 * 1024);
    (void)fcntl(out_pipe[1], F_SETPIPE_SZ, 1024 * 1024);
#endif

    /* Prevent leaked parent pipe ends into other spawned workers */
    fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
    fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);

    std::vector<char *> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(exe_path);
    for (const auto &a : args) {
        argv.push_back(const_cast<char *>(a.c_str()));
    }
    argv.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) {
        err_out = "fork() failed";
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return false;
    }
    if (pid == 0) {
        /* Child */
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        execv(exe_path, argv.data());
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    out.pid = pid;
    out.stdin_write = in_pipe[1];
    out.stdout_read = out_pipe[0];
    return true;
}

void close_write_handle(IpcWriteHandle &h) {
    if (h >= 0) {
        close(h);
        h = -1;
    }
}

void close_read_handle(IpcReadHandle &h) {
    if (h >= 0) {
        close(h);
        h = -1;
    }
}

int wait_worker(WorkerProc &w) {
    if (w.pid <= 0) return -1;
    int status = 0;
    while (waitpid(w.pid, &status, 0) < 0 && errno == EINTR) {}
    w.pid = -1;
    close_write_handle(w.stdin_write);
    close_read_handle(w.stdout_read);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

void kill_worker(WorkerProc &w) {
    if (w.pid > 0) {
        kill(w.pid, SIGKILL);
        int status = 0;
        while (waitpid(w.pid, &status, 0) < 0 && errno == EINTR) {}
        w.pid = -1;
    }
    close_write_handle(w.stdin_write);
    close_read_handle(w.stdout_read);
}

bool ipc_read_exact(IpcReadHandle h, void *buf, size_t n) {
    uint8_t *p = static_cast<uint8_t *>(buf);
    size_t rem = n;
    while (rem > 0) {
        ssize_t got = read(h, p, rem);
        if (got < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (got == 0) return false;
        p += got;
        rem -= static_cast<size_t>(got);
    }
    return true;
}

bool ipc_write_exact(IpcWriteHandle h, const void *buf, size_t n) {
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    size_t rem = n;
    while (rem > 0) {
        ssize_t wrote = write(h, p, rem);
        if (wrote < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (wrote == 0) return false;
        p += wrote;
        rem -= static_cast<size_t>(wrote);
    }
    return true;
}

bool detach_worker_ipc_handles(IpcReadHandle &in_h, IpcWriteHandle &out_h) {
    in_h  = dup(STDIN_FILENO);
    out_h = dup(STDOUT_FILENO);
    if (in_h < 0 || out_h < 0) return false;
    fflush(stdout);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, STDOUT_FILENO);
        close(devnull);
    }
    return true;
}

int get_cpu_count() {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? static_cast<int>(n) : 4;
}

#endif /* _WIN32 */
