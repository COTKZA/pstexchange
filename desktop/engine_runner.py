"""Subprocess runner for the native C/C++ `pststream` engine.

Uses a Windows Job Object (via stdlib ctypes, zero pywin32 needed) so cancelling
or closing the Desktop App guarantees the Coordinator and all Worker processes
terminate immediately without leaving orphan processes behind.
"""

from __future__ import annotations

import ctypes
from ctypes import wintypes
import json
import os
import signal
import subprocess
import sys
import threading
from dataclasses import dataclass
from typing import Callable, Optional


@dataclass
class ConvertOptions:
    input_pst: str
    output_dir: str
    base_name: str = ""
    max_part_bytes: int = 10 * 1024 * 1024 * 1024
    level: int = 1            # 0 = Store, 1 = Fast SIMD, 6 = Balanced
    workers: int = 0          # 0 = Auto
    include_deleted: bool = False
    save_rtf: bool = True
    prefer_utf8: bool = False
    ordered: bool = False
    skip_file: str = ""
    start_part: int = 1


def find_engine_binary() -> str:
    """Locate `pststream.exe` (Windows) or `pststream` (Linux/macOS)."""
    exe_name = "pststream.exe" if sys.platform == "win32" else "pststream"
    candidates = []

    if getattr(sys, "frozen", False):
        # PyInstaller --onedir / --onefile
        exe_dir = os.path.dirname(sys.executable)
        candidates.append(os.path.join(exe_dir, exe_name))
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            candidates.append(os.path.join(meipass, exe_name))
            candidates.append(os.path.join(meipass, "bin", exe_name))

    project_root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    candidates.extend([
        os.path.join(project_root, "bin", exe_name),
        os.path.join(project_root, "engine", "build", exe_name),
        os.path.join(os.getcwd(), "bin", exe_name),
        os.path.join(os.getcwd(), exe_name),
    ])

    for path in candidates:
        if os.path.isfile(path):
            return path

    # Fall back to PATH
    return exe_name


# ---------------------------------------------------------------------------
# Windows Job Object helper (ensures process tree termination on Cancel/Exit)
# ---------------------------------------------------------------------------
class _WinJobObject:
    """Minimal ctypes wrapper around Win32 Job Objects with KILL_ON_JOB_CLOSE."""

    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
    JobObjectExtendedLimitInformation = 9

    def __init__(self) -> None:
        self._handle = None
        if sys.platform != "win32":
            return
        k32 = ctypes.windll.kernel32
        k32.CreateJobObjectW.restype = wintypes.HANDLE
        k32.CreateJobObjectW.argtypes = [wintypes.LPVOID, wintypes.LPCWSTR]
        job = k32.CreateJobObjectW(None, None)
        if not job:
            return

        class IO_COUNTERS(ctypes.Structure):
            _fields_ = [
                ("ReadOperationCount", ctypes.c_uint64),
                ("WriteOperationCount", ctypes.c_uint64),
                ("OtherOperationCount", ctypes.c_uint64),
                ("ReadTransferCount", ctypes.c_uint64),
                ("WriteTransferCount", ctypes.c_uint64),
                ("OtherTransferCount", ctypes.c_uint64),
            ]

        class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
            _fields_ = [
                ("PerProcessUserTimeLimit", ctypes.c_int64),
                ("PerJobUserTimeLimit", ctypes.c_int64),
                ("LimitFlags", wintypes.DWORD),
                ("MinimumWorkingSetSize", ctypes.c_size_t),
                ("MaximumWorkingSetSize", ctypes.c_size_t),
                ("ActiveProcessLimit", wintypes.DWORD),
                ("Affinity", ctypes.c_size_t),
                ("PriorityClass", wintypes.DWORD),
                ("SchedulingClass", wintypes.DWORD),
            ]

        class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
            _fields_ = [
                ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION),
                ("IoInfo", IO_COUNTERS),
                ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t),
                ("PeakProcessMemoryUsed", ctypes.c_size_t),
                ("PeakJobMemoryUsed", ctypes.c_size_t),
            ]

        info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
        info.BasicLimitInformation.LimitFlags = self.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        k32.SetInformationJobObject.argtypes = [
            wintypes.HANDLE,
            ctypes.c_int,
            wintypes.LPVOID,
            wintypes.DWORD,
        ]
        k32.SetInformationJobObject.restype = wintypes.BOOL
        if k32.SetInformationJobObject(
            job,
            self.JobObjectExtendedLimitInformation,
            ctypes.byref(info),
            ctypes.sizeof(info),
        ):
            self._handle = job
        else:
            k32.CloseHandle(job)

    def assign(self, proc: subprocess.Popen) -> None:
        if not self._handle or sys.platform != "win32":
            return
        k32 = ctypes.windll.kernel32
        k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
        k32.AssignProcessToJobObject.restype = wintypes.BOOL
        # subprocess.Popen._handle is the Win32 PROCESS HANDLE
        proc_handle = getattr(proc, "_handle", None)
        if proc_handle:
            k32.AssignProcessToJobObject(self._handle, int(proc_handle))

    def terminate_all(self) -> None:
        if not self._handle or sys.platform != "win32":
            return
        k32 = ctypes.windll.kernel32
        k32.TerminateJobObject.argtypes = [wintypes.HANDLE, wintypes.UINT]
        k32.TerminateJobObject.restype = wintypes.BOOL
        k32.TerminateJobObject(self._handle, 130)

    def close(self) -> None:
        if self._handle and sys.platform == "win32":
            ctypes.windll.kernel32.CloseHandle(self._handle)
            self._handle = None


class EngineRunner:
    """Runs `pststream` in the background and streams JSON progress events."""

    def __init__(self, engine_path: Optional[str] = None) -> None:
        self.engine_path = engine_path or find_engine_binary()
        self._proc: Optional[subprocess.Popen] = None
        self._job: Optional[_WinJobObject] = None
        self._lock = threading.Lock()
        self._cancelled = False

    def build_command(self, opts: ConvertOptions) -> list[str]:
        cmd = [
            self.engine_path,
            "--input", opts.input_pst,
            "--output-dir", opts.output_dir,
            "--max-part-bytes", str(int(opts.max_part_bytes)),
            "--level", str(int(opts.level)),
            "--workers", str(int(opts.workers)),
            "--start-part", str(int(opts.start_part)),
        ]
        if opts.base_name:
            cmd.extend(["--base-name", opts.base_name])
        if opts.include_deleted:
            cmd.append("--include-deleted")
        if not opts.save_rtf:
            cmd.append("--no-rtf")
        if opts.prefer_utf8:
            cmd.append("--prefer-utf8")
        if opts.ordered:
            cmd.append("--ordered")
        if opts.skip_file:
            cmd.extend(["--skip-file", opts.skip_file])
        return cmd

    def run(
        self,
        opts: ConvertOptions,
        on_event: Callable[[dict], None],
    ) -> int:
        """Blocking call (run inside a worker thread). Returns engine exit code."""
        cmd = self.build_command(opts)
        os.makedirs(opts.output_dir, exist_ok=True)

        popen_kwargs: dict = {
            "stdout": subprocess.DEVNULL,
            "stderr": subprocess.PIPE,
            "text": True,
            "encoding": "utf-8",
            "errors": "replace",
            "bufsize": 1,
        }
        if sys.platform == "win32":
            popen_kwargs["creationflags"] = (
                subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP
            )
        else:
            popen_kwargs["start_new_session"] = True

        with self._lock:
            self._cancelled = False
            self._job = _WinJobObject() if sys.platform == "win32" else None
            try:
                self._proc = subprocess.Popen(cmd, **popen_kwargs)
            except FileNotFoundError:
                if self._job:
                    self._job.close()
                    self._job = None
                on_event({
                    "type": "error",
                    "message": f"ไม่พบไฟล์ Engine: {self.engine_path}\nกรุณารัน build_engine.bat ก่อนใช้งาน",
                })
                return 127
            if self._job:
                self._job.assign(self._proc)

        assert self._proc is not None and self._proc.stderr is not None
        last_non_json = []
        saw_terminal = False

        try:
            for raw_line in self._proc.stderr:
                line = raw_line.strip()
                if not line:
                    continue
                if line.startswith("{"):
                    try:
                        ev = json.loads(line)
                    except json.JSONDecodeError:
                        last_non_json.append(line)
                        continue
                    if ev.get("type") in ("done", "error", "cancelled"):
                        saw_terminal = True
                    on_event(ev)
                else:
                    last_non_json.append(line)
                    if len(last_non_json) > 20:
                        last_non_json.pop(0)

            rc = self._proc.wait()
        finally:
            with self._lock:
                if self._job:
                    self._job.close()
                    self._job = None
                self._proc = None

        if not saw_terminal:
            if self._cancelled:
                on_event({"type": "cancelled"})
            elif rc != 0:
                detail = "\n".join(last_non_json[-5:]) or f"Engine exited with code {rc}"
                on_event({"type": "error", "message": detail})
        return rc

    def cancel(self) -> None:
        with self._lock:
            self._cancelled = True
            proc = self._proc
            job = self._job
        if not proc:
            return
        try:
            if sys.platform == "win32":
                # First try graceful CTRL_BREAK so Coordinator cleans up .partial cleanly
                try:
                    proc.send_signal(signal.CTRL_BREAK_EVENT)
                    proc.wait(timeout=2.0)
                    return
                except Exception:
                    pass
                # Hard-kill entire process tree via Job Object (zero orphan workers)
                if job:
                    job.terminate_all()
                else:
                    proc.kill()
            else:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                    proc.wait(timeout=2.0)
                    return
                except Exception:
                    pass
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        except Exception:
            pass
