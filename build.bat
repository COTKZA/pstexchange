@echo off
setlocal
cd /d "%~dp0"
set "PYTHONUTF8=1"
set "PYTHONIOENCODING=utf-8"

where python >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Python is not installed or not found in PATH.
    pause
    exit /b 1
)

python -u -c "import pathlib, re, sys; p=pathlib.Path(sys.argv[1]); m='#__PSTSTREAM_PY_'+'RUNNER__'; src=re.split(r'\r?\n'+m+r'\r?\n', p.read_text(encoding='utf-8'), maxsplit=1)[1]; sys.argv=[str(p)]+sys.argv[2:]; exec(compile(src, str(p), 'exec'), {'__name__':'__main__', '__file__':str(p)})" "%~f0" %* & exit /b
#__PSTSTREAM_PY_RUNNER__
"""PSTStream Interactive Colored Build Runner with Live % Progress & ETA."""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

PROJECT_ROOT = Path(__file__).resolve().parent
TIMINGS_CACHE = PROJECT_ROOT / "build" / ".build_timings.json"
LOG_FILE = PROJECT_ROOT / "build" / "last_build.log"

DEPS = [
    (
        "libdeflate",
        PROJECT_ROOT / "engine" / "third_party" / "libdeflate",
        PROJECT_ROOT / "engine" / "third_party" / "libdeflate" / "CMakeLists.txt",
        "https://github.com/ebiggers/libdeflate.git",
        "ff712ddfbc808567b518ec6aba19d49e54006c0b",
    ),
    (
        "libpst",
        PROJECT_ROOT / "engine" / "third_party" / "libpst",
        PROJECT_ROOT / "engine" / "third_party" / "libpst" / "src" / "libpst.c",
        "https://github.com/pst-format/libpst.git",
        "cc600ee98c4ed23b8ab0bc2cf6b6c6e9cb587e89",
    ),
]


# ---------------------------------------------------------------------------
# ANSI Colors & Windows VT100 Console Setup
# ---------------------------------------------------------------------------
def enable_windows_ansi() -> bool:
    if os.environ.get("NO_COLOR"):
        return False
    if sys.platform != "win32":
        return True
    try:
        import atexit
        k32 = ctypes.windll.kernel32
        orig_out_cp = k32.GetConsoleOutputCP()
        if orig_out_cp and orig_out_cp != 65001:
            k32.SetConsoleOutputCP(65001)
            atexit.register(k32.SetConsoleOutputCP, orig_out_cp)
        handle = k32.GetStdHandle(-11)  # STD_OUTPUT_HANDLE
        mode = ctypes.c_uint32()
        if k32.GetConsoleMode(handle, ctypes.byref(mode)):
            ENABLE_VIRTUAL_TERMINAL_PROCESSING = 0x0004
            k32.SetConsoleMode(
                handle, mode.value | ENABLE_VIRTUAL_TERMINAL_PROCESSING
            )
        return True
    except Exception:
        return True


USE_COLOR = enable_windows_ansi()
if hasattr(sys.stdout, "reconfigure"):
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
if hasattr(sys.stderr, "reconfigure"):
    try:
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass


class C:
    RESET = "\033[0m" if USE_COLOR else ""
    BOLD = "\033[1m" if USE_COLOR else ""
    DIM = "\033[2m" if USE_COLOR else ""
    CYAN = "\033[38;5;45m" if USE_COLOR else ""
    BLUE = "\033[38;5;75m" if USE_COLOR else ""
    GREEN = "\033[38;5;84m" if USE_COLOR else ""
    YELLOW = "\033[38;5;221m" if USE_COLOR else ""
    MAGENTA = "\033[38;5;177m" if USE_COLOR else ""
    RED = "\033[38;5;203m" if USE_COLOR else ""
    WHITE = "\033[38;5;255m" if USE_COLOR else ""
    GRAY = "\033[38;5;244m" if USE_COLOR else ""
    DARK_GRAY = "\033[38;5;238m" if USE_COLOR else ""


SPINNER_FRAMES = ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"]


def fmt_time(seconds: float) -> str:
    s = max(0, int(round(seconds)))
    m, sec = divmod(s, 60)
    if m >= 60:
        h, m = divmod(m, 60)
        return f"{h:d}:{m:02d}:{sec:02d}"
    return f"{m:02d}:{sec:02d}"


def fmt_size(num_bytes: int) -> str:
    if num_bytes >= 1024 * 1024:
        return f"{num_bytes / (1024 * 1024):.2f} MB"
    if num_bytes >= 1024:
        return f"{num_bytes / 1024:.1f} KB"
    return f"{num_bytes} B"


def bar_color_for_pct(pct: float) -> str:
    if pct >= 85.0:
        return C.GREEN
    if pct >= 45.0:
        return C.CYAN
    return C.YELLOW


def render_bar(pct: float, width: int = 26) -> str:
    clamped = max(0.0, min(100.0, pct))
    filled_exact = (clamped / 100.0) * width
    filled = int(filled_exact)
    rem = width - filled
    col = bar_color_for_pct(clamped)
    if rem > 0 and (filled_exact - filled) >= 0.5:
        return f"{col}{'█' * filled}▌{C.DARK_GRAY}{'░' * (rem - 1)}{C.RESET}"
    return f"{col}{'█' * filled}{C.DARK_GRAY}{'░' * rem}{C.RESET}"


# ---------------------------------------------------------------------------
# Build Timing Memory (improves ETA accuracy across runs)
# ---------------------------------------------------------------------------
DEFAULT_DURATIONS = {
    "deps": 1.0,
    "engine": 8.0,
    "desktop": 24.0,
    "verify": 3.5,
}


def load_timings() -> dict[str, float]:
    data = dict(DEFAULT_DURATIONS)
    try:
        if TIMINGS_CACHE.is_file():
            saved = json.loads(TIMINGS_CACHE.read_text(encoding="utf-8"))
            for k, v in saved.items():
                if isinstance(v, (int, float)) and v > 0.2:
                    data[k] = float(v)
    except Exception:
        pass
    return data


def save_timings(timings: dict[str, float]) -> None:
    try:
        TIMINGS_CACHE.parent.mkdir(parents=True, exist_ok=True)
        TIMINGS_CACHE.write_text(json.dumps(timings, indent=2), encoding="utf-8")
    except Exception:
        pass


# ---------------------------------------------------------------------------
# Stage Model & Live Progress Renderer
# ---------------------------------------------------------------------------
@dataclass
class BuildStage:
    key: str
    title: str
    est_seconds: float
    weight: float = 0.0
    start_pct: float = 0.0
    local_pct: float = 0.0
    status: str = "pending"  # pending | running | done | skipped | failed
    detail: str = ""
    actual_seconds: float = 0.0


class ProgressUI:
    def __init__(self, stages: list[BuildStage], verbose: bool = False) -> None:
        self.stages = stages
        self.verbose = verbose
        self.is_tty = sys.stdout.isatty()
        self.start_time = time.monotonic()
        self.current_idx = 0
        self.stage_start_time = self.start_time
        self.spin_idx = 0
        self._lock = threading.Lock()
        self._stop_event = threading.Event()
        self._thread: threading.Thread | None = None
        self._last_non_tty_pct = -10.0
        self._last_line_len = 0

        total_est = sum(s.est_seconds for s in stages if s.status != "skipped") or 1.0
        acc = 0.0
        for s in stages:
            if s.status == "skipped":
                s.weight = 0.0
                s.start_pct = acc
            else:
                s.weight = (s.est_seconds / total_est) * 100.0
                s.start_pct = acc
                acc += s.weight

    def print_banner(self, mode_label: str) -> None:
        bar = "─" * 62
        print()
        print(f"{C.CYAN}╭{bar}{C.RESET}")
        print(f"{C.CYAN}│{C.RESET}  {C.BOLD}{C.WHITE}PSTStream All-in-One Windows Builder{C.RESET}")
        print(
            f"{C.CYAN}│{C.RESET}  {C.GRAY}โหมด:{C.RESET} {C.YELLOW}{mode_label}{C.RESET}  "
            f"{C.DARK_GRAY}·{C.RESET}  {C.GRAY}bin\\pststream.exe + dist\\PST2EML\\{C.RESET}"
        )
        print(f"{C.CYAN}╰{bar}{C.RESET}")
        print()

    def _compute_overall(self) -> tuple[float, float, float]:
        now = time.monotonic()
        elapsed = now - self.start_time
        done_pct = 0.0
        eta = 0.0

        for s in self.stages:
            if s.status == "done":
                done_pct += s.weight
            elif s.status == "running":
                stage_elapsed = now - self.stage_start_time
                time_hint = min(92.0, (stage_elapsed / s.est_seconds) * 88.0) if s.est_seconds > 0 else 0.0
                eff_local = min(99.0, max(s.local_pct, time_hint))
                done_pct += s.weight * (eff_local / 100.0)

                if eff_local >= 15.0:
                    rate_rem = stage_elapsed * ((100.0 - eff_local) / eff_local)
                    est_rem = max(0.0, s.est_seconds - stage_elapsed)
                    stage_rem = 0.65 * rate_rem + 0.35 * est_rem
                else:
                    stage_rem = max(0.5, s.est_seconds - stage_elapsed)
                eta += stage_rem
            elif s.status == "pending":
                eta += s.est_seconds

        overall_pct = max(0.0, min(99.9, done_pct))
        if all(s.status in ("done", "skipped") for s in self.stages):
            overall_pct = 100.0
            eta = 0.0
        return overall_pct, elapsed, eta

    def _clear_live_line(self) -> None:
        if self.is_tty and self._last_line_len > 0:
            sys.stdout.write("\r" + (" " * self._last_line_len) + "\r")
            sys.stdout.flush()
            self._last_line_len = 0

    def _draw_live(self, force_non_tty: bool = False) -> None:
        pct, elapsed, eta = self._compute_overall()
        rem_pct = max(0.0, 100.0 - pct)
        cur = self.stages[self.current_idx]
        spin = SPINNER_FRAMES[self.spin_idx % len(SPINNER_FRAMES)]
        self.spin_idx += 1

        bar = render_bar(pct, width=26)
        col = bar_color_for_pct(pct)
        detail = cur.detail or cur.title
        if len(detail) > 36:
            detail = detail[:33] + "..."

        status_line = (
            f"  {C.CYAN}{spin}{C.RESET} {bar} "
            f"{C.BOLD}{col}{pct:5.1f}%{C.RESET} "
            f"{C.GRAY}(เหลือ {rem_pct:4.1f}%){C.RESET}  "
            f"{C.YELLOW}เหลือ ~{fmt_time(eta)}{C.RESET}  "
            f"{C.DARK_GRAY}│{C.RESET} {C.DIM}ใช้ไป {fmt_time(elapsed)}{C.RESET}  "
            f"{C.BLUE}{detail}{C.RESET}"
        )

        if self.is_tty:
            cols = shutil.get_terminal_size((120, 30)).columns
            plain_len = len(re.sub(r"\033\[[0-9;]*m", "", status_line))
            if plain_len >= cols:
                status_line = (
                    f"  {C.CYAN}{spin}{C.RESET} {render_bar(pct, 18)} "
                    f"{C.BOLD}{col}{pct:5.1f}%{C.RESET} "
                    f"{C.YELLOW}เหลือ ~{fmt_time(eta)}{C.RESET} "
                    f"{C.GRAY}{detail[:22]}{C.RESET}"
                )
                plain_len = len(re.sub(r"\033\[[0-9;]*m", "", status_line))
            pad = max(0, self._last_line_len - plain_len)
            sys.stdout.write("\r" + status_line + (" " * pad))
            sys.stdout.flush()
            self._last_line_len = plain_len
        else:
            if force_non_tty or (pct - self._last_non_tty_pct >= 8.0):
                self._last_non_tty_pct = pct
                print(status_line, flush=True)

    def start_ticker(self) -> None:
        if not self.is_tty or self.verbose:
            return
        self._stop_event.clear()

        def _loop() -> None:
            while not self._stop_event.wait(0.12):
                with self._lock:
                    self._draw_live()

        self._thread = threading.Thread(target=_loop, daemon=True)
        self._thread.start()

    def stop_ticker(self) -> None:
        self._stop_event.set()
        if self._thread is not None:
            self._thread.join(timeout=1.0)
            self._thread = None
        with self._lock:
            self._clear_live_line()

    def begin_stage(self, idx: int, detail: str = "") -> None:
        with self._lock:
            self._clear_live_line()
            self.current_idx = idx
            self.stage_start_time = time.monotonic()
            s = self.stages[idx]
            s.status = "running"
            s.local_pct = 0.0
            s.detail = detail or s.title
            active_num = sum(1 for x in self.stages[: idx + 1] if x.status != "skipped")
            active_tot = sum(1 for x in self.stages if x.status != "skipped")
            print(
                f"{C.CYAN}▸ [{active_num}/{active_tot}]{C.RESET} "
                f"{C.BOLD}{C.WHITE}{s.title}{C.RESET} "
                f"{C.GRAY}(ประมาณ ~{fmt_time(s.est_seconds)}){C.RESET}",
                flush=True,
            )
            self._draw_live(force_non_tty=True)

    def update_stage(self, local_pct: float | None = None, detail: str | None = None) -> None:
        with self._lock:
            s = self.stages[self.current_idx]
            if local_pct is not None:
                s.local_pct = max(s.local_pct, min(99.0, local_pct))
            if detail:
                s.detail = detail
            if not self.verbose:
                self._draw_live(force_non_tty=False)

    def finish_stage(self, idx: int, ok: bool, note: str = "") -> float:
        with self._lock:
            self._clear_live_line()
            s = self.stages[idx]
            s.actual_seconds = time.monotonic() - self.stage_start_time
            s.status = "done" if ok else "failed"
            s.local_pct = 100.0 if ok else s.local_pct
            pct, _, eta = self._compute_overall()
            if ok:
                extra = f"  {C.GRAY}· {note}{C.RESET}" if note else ""
                eta_txt = f"  {C.YELLOW}เหลืออีก ~{fmt_time(eta)}{C.RESET}" if pct < 99.9 else ""
                print(
                    f"  {C.GREEN}✓ เสร็จสิ้น{C.RESET} {C.WHITE}{s.title}{C.RESET} "
                    f"{C.DIM}({fmt_time(s.actual_seconds)}){C.RESET}"
                    f"  {C.GREEN}{pct:5.1f}%{C.RESET}{eta_txt}{extra}",
                    flush=True,
                )
            else:
                print(
                    f"  {C.RED}✗ ล้มเหลว:{C.RESET} {C.WHITE}{s.title}{C.RESET} "
                    f"{C.RED}{note}{C.RESET}",
                    flush=True,
                )
            print(flush=True)
            return s.actual_seconds

    def skip_stage(self, idx: int, reason: str) -> None:
        with self._lock:
            self._clear_live_line()
            s = self.stages[idx]
            s.status = "skipped"
            print(f"  {C.GRAY}○ ข้าม:{C.RESET} {C.DIM}{s.title} ({reason}){C.RESET}\n", flush=True)


# ---------------------------------------------------------------------------
# Subprocess Runner with Real-Time Output Parsing
# ---------------------------------------------------------------------------
def run_streamed(
    cmd: list[str],
    ui: ProgressUI,
    log_fp,
    on_line: Callable[[str], None] | None = None,
    cwd: Path = PROJECT_ROOT,
) -> tuple[int, list[str]]:
    log_fp.write(f"\n>>> CMD: {' '.join(cmd)}\n")
    log_fp.flush()

    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )
    tail: list[str] = []
    assert proc.stdout is not None
    for raw in proc.stdout:
        line = raw.rstrip("\r\n")
        log_fp.write(line + "\n")
        if line:
            tail.append(line)
            if len(tail) > 40:
                tail.pop(0)
            if ui.verbose:
                print(f"    {C.DIM}{line}{C.RESET}", flush=True)
            if on_line is not None:
                on_line(line)
    rc = proc.wait()
    log_fp.flush()
    return rc, tail


# ---------------------------------------------------------------------------
# Build Stages Implementation
# ---------------------------------------------------------------------------
def stage_deps(ui: ProgressUI, log_fp) -> tuple[bool, str, list[str]]:
    fetched = []
    total = len(DEPS)
    for i, (name, dep_dir, marker, repo, rev) in enumerate(DEPS):
        base = (i / total) * 100.0
        span = 100.0 / total
        if marker.is_file():
            ui.update_stage(base + span, f"{name} พร้อมใช้งาน")
            continue

        ui.update_stage(base + 2.0, f"กำลังดาวน์โหลด {name}...")
        if shutil.which("git") is None:
            return False, f"ไม่พบคำสั่ง git สำหรับโหลด {name}", []

        if dep_dir.exists():
            shutil.rmtree(dep_dir, ignore_errors=True)

        def _parse_git(line: str) -> None:
            m = re.search(r"(\d+)%", line)
            if m:
                ui.update_stage(
                    base + (int(m.group(1)) / 100.0) * (span * 0.8),
                    f"Cloning {name} ({m.group(1)}%)",
                )

        rc, tail = run_streamed(["git", "clone", "--progress", repo, str(dep_dir)], ui, log_fp, _parse_git)
        if rc != 0:
            return False, f"clone {name} ไม่สำเร็จ", tail

        ui.update_stage(base + span * 0.9, f"Checkout {name} @ {rev[:7]}")
        rc, tail = run_streamed(["git", "-C", str(dep_dir), "checkout", rev], ui, log_fp)
        if rc != 0 or not marker.is_file():
            return False, f"checkout {name} ({rev[:7]}) ไม่สำเร็จ", tail
        fetched.append(name)

    note = f"โหลดเพิ่ม: {', '.join(fetched)}" if fetched else "libdeflate + libpst พร้อมแล้ว"
    return True, note, []


def stage_engine(ui: ProgressUI, log_fp) -> tuple[bool, str, list[str]]:
    if shutil.which("docker") is None:
        return False, "ไม่พบ Docker CLI ใน PATH กรุณาติดตั้ง Docker Desktop", []

    ui.update_stage(5.0, "กำลังตรวจสอบ Docker Engine...")
    rc, tail = run_streamed(["docker", "info", "--format", "{{.ServerVersion}}"], ui, log_fp)
    if rc != 0:
        return False, "Docker Engine ยังไม่ได้เปิด — กรุณาเปิด Docker Desktop แล้วลองใหม่", tail

    (PROJECT_ROOT / "bin").mkdir(parents=True, exist_ok=True)
    ui.update_stage(12.0, "Docker BuildKit: เตรียม build context...")

    def _parse_docker(line: str) -> None:
        m_step = re.search(r"\[builder\s+(\d+)/(\d+)\]", line)
        if m_step:
            cur_s, tot_s = int(m_step.group(1)), int(m_step.group(2))
            p = 15.0 + (cur_s / tot_s) * 55.0
            ui.update_stage(p, f"Docker builder [{cur_s}/{tot_s}]")
            return
        m_cmake = re.search(r"\[\s*(\d+)%\]\s+(Building|Linking)\s+(.+)", line)
        if m_cmake:
            cp = int(m_cmake.group(1))
            p = 65.0 + (cp / 100.0) * 28.0
            target = m_cmake.group(3).split("/")[-1][:24]
            ui.update_stage(p, f"CMake [{cp}%] {target}")
            return
        if "exporting to client directory" in line:
            ui.update_stage(95.0, "กำลังส่งออก bin\\pststream.exe...")

    rc, tail = run_streamed(
        [
            "docker",
            "build",
            "--progress=plain",
            "--target",
            "export",
            "--output",
            "type=local,dest=bin",
            "-f",
            "engine/Dockerfile.win-builder",
            ".",
        ],
        ui,
        log_fp,
        _parse_docker,
    )
    if rc != 0:
        return False, "docker build ไม่สำเร็จ", tail

    exe = PROJECT_ROOT / "bin" / "pststream.exe"
    if not exe.is_file():
        return False, "ไม่พบไฟล์ bin\\pststream.exe หลังบิลด์เสร็จ", tail

    ui.update_stage(98.0, "ตรวจสอบเวอร์ชัน bin\\pststream.exe...")
    ver_res = subprocess.run([str(exe), "--version"], capture_output=True, text=True)
    if ver_res.returncode != 0:
        return False, "bin\\pststream.exe ทำงานไม่ได้", [ver_res.stderr.strip()]
    return True, f"{fmt_size(exe.stat().st_size)} · {ver_res.stdout.strip()}", []


PYI_MILESTONES: list[tuple[str, float, str]] = [
    ("Looking for Python shared library", 10.0, "PyInstaller: โหลด Python runtime..."),
    ("Analyzing modules for base_library.zip", 18.0, "PyInstaller: วิเคราะห์ stdlib..."),
    ("Caching module dependency graph", 30.0, "PyInstaller: สร้าง dependency graph..."),
    ("hook-PyQt5.py", 38.0, "PyInstaller: วิเคราะห์ PyQt5..."),
    ("hook-PyQt5.QtCore.py", 46.0, "PyInstaller: วิเคราะห์ QtCore..."),
    ("hook-PyQt5.QtWidgets.py", 56.0, "PyInstaller: วิเคราะห์ QtWidgets..."),
    ("hook-PyQt5.QtGui.py", 66.0, "PyInstaller: วิเคราะห์ QtGui..."),
    ("post-graph stage", 76.0, "PyInstaller: จัดกลุ่มไฟล์ & DLL..."),
    ("Creating base_library.zip", 82.0, "PyInstaller: สร้าง base_library.zip..."),
    ("Looking for dynamic libraries", 86.0, "PyInstaller: รวบรวม Qt5 DLLs..."),
    ("Building PYZ", 90.0, "PyInstaller: บีบอัด PYZ archive..."),
    ("Building PKG", 93.0, "PyInstaller: สร้าง PKG..."),
    ("Building EXE", 96.0, "PyInstaller: สร้าง PST2EML.exe..."),
    ("Building COLLECT", 98.0, "PyInstaller: แพ็กเกจลง dist\\PST2EML\\..."),
    ("Build complete!", 99.0, "PyInstaller: แพ็กเกจเสร็จสมบูรณ์"),
]


def stage_desktop(ui: ProgressUI, log_fp) -> tuple[bool, str, list[str]]:
    ui.update_stage(3.0, "ตรวจสอบ PyQt5 และ PyInstaller...")
    for pkg, pip_args in [
        ("PyQt5", ["-r", str(PROJECT_ROOT / "desktop" / "requirements-desktop.txt")]),
        ("PyInstaller", ["pyinstaller"]),
    ]:
        chk = subprocess.run(
            [sys.executable, "-c", f"import {pkg}"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if chk.returncode != 0:
            ui.update_stage(5.0, f"กำลังติดตั้ง {pkg}...")
            rc, tail = run_streamed([sys.executable, "-m", "pip", "install", *pip_args], ui, log_fp)
            if rc != 0:
                return False, f"ติดตั้ง {pkg} ไม่สำเร็จ", tail

    work_dir = PROJECT_ROOT / "build" / "PST2EML"
    if work_dir.exists():
        shutil.rmtree(work_dir, ignore_errors=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    ui.update_stage(8.0, "เริ่ม PyInstaller (PST2EML.spec)...")

    def _parse_pyi(line: str) -> None:
        for needle, pct, label in PYI_MILESTONES:
            if needle in line:
                ui.update_stage(pct, label)
                return

    rc, tail = run_streamed(
        [sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "PST2EML.spec"],
        ui,
        log_fp,
        _parse_pyi,
    )
    if rc != 0:
        return False, "PyInstaller บิลด์ไม่สำเร็จ", tail

    app_exe = PROJECT_ROOT / "dist" / "PST2EML" / "PST2EML.exe"
    bundled_engine = PROJECT_ROOT / "dist" / "PST2EML" / "_internal" / "pststream.exe"
    if not app_exe.is_file():
        return False, "ไม่พบ dist\\PST2EML\\PST2EML.exe", tail
    if not bundled_engine.is_file():
        return False, "ไม่พบ pststream.exe ภายใน dist\\PST2EML\\_internal\\", tail

    return True, f"PST2EML.exe ({fmt_size(app_exe.stat().st_size)})", []


def stage_verify(ui: ProgressUI, log_fp) -> tuple[bool, str, list[str]]:
    ui.update_stage(10.0, "ทดสอบ Engine self-test & ZIP64...")

    def _parse_verify(line: str) -> None:
        if "[1/3]" in line:
            ui.update_stage(25.0, "Verify [1/3] ทดสอบ Engine + ZIP64...")
        elif "ZIP64 validation OK" in line:
            ui.update_stage(60.0, "Verify: ZIP64 ภาษาไทย UTF-8 ผ่านแล้ว")
        elif "[2/3]" in line:
            ui.update_stage(75.0, "Verify [2/3] ทดสอบ JSON protocol...")
        elif "ALL CHECKS PASSED!" in line:
            ui.update_stage(99.0, "Verify: ผ่านทุกการทดสอบ!")

    rc, tail = run_streamed(
        [sys.executable, str(PROJECT_ROOT / "tests" / "verify_pststream.py")],
        ui,
        log_fp,
        _parse_verify,
    )
    if rc != 0:
        return False, "ชุดทดสอบ verify_pststream.py ไม่ผ่าน", tail
    return True, "ALL CHECKS PASSED!", []


# ---------------------------------------------------------------------------
# Main Entry Point
# ---------------------------------------------------------------------------
def parse_args(argv: list[str]) -> argparse.Namespace:
    p = argparse.ArgumentParser(
        prog="build.bat",
        description="PSTStream All-in-One Windows Builder (Engine + Desktop App + Verify)",
    )
    p.add_argument(
        "--fast",
        "--skip-engine",
        dest="fast",
        action="store_true",
        help="Skip Docker engine rebuild if bin\\pststream.exe already exists",
    )
    p.add_argument(
        "--engine-only",
        action="store_true",
        help="Build only bin\\pststream.exe (+ Verify)",
    )
    p.add_argument(
        "--no-verify",
        action="store_true",
        help="Skip tests\\verify_pststream.py",
    )
    p.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="Print raw compiler/PyInstaller logs",
    )
    p.add_argument(
        "--no-pause",
        action="store_true",
        help="Exit immediately without waiting for a keypress",
    )
    return p.parse_args(argv)


def wait_any_key_to_exit() -> None:
    if not sys.stdin.isatty():
        return
    print(f"  {C.CYAN}กดปุ่มใดก็ได้เพื่อปิดโปรแกรม...{C.RESET}", end="", flush=True)
    if sys.platform == "win32":
        import msvcrt

        while msvcrt.kbhit():
            msvcrt.getwch()
        ch = msvcrt.getwch()
        if ch in ("\x00", "\xe0"):
            msvcrt.getwch()
    else:
        try:
            input()
        except EOFError:
            pass
    print()


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    timings = load_timings()

    engine_exists = (PROJECT_ROOT / "bin" / "pststream.exe").is_file()
    do_engine = (not args.fast) or (not engine_exists)
    do_desktop = not args.engine_only
    do_verify = not args.no_verify

    stages = [
        BuildStage("deps", "ตรวจสอบซอร์ส third_party (libdeflate + libpst)", timings["deps"]),
        BuildStage("engine", "บิลด์ Native Engine (bin\\pststream.exe)", timings["engine"]),
        BuildStage("desktop", "แพ็กเกจ Desktop App (dist\\PST2EML\\PST2EML.exe)", timings["desktop"]),
        BuildStage("verify", "รันชุดทดสอบอัตโนมัติ (verify_pststream.py)", timings["verify"]),
    ]
    if not do_engine:
        stages[0].status = "skipped"
        stages[1].status = "skipped"
    if not do_desktop:
        stages[2].status = "skipped"
    if not do_verify:
        stages[3].status = "skipped"

    mode_parts = []
    mode_parts.append("Full Engine" if do_engine else "Fast (ใช้ Engine เดิม)")
    if do_desktop:
        mode_parts.append("Desktop App")
    if do_verify:
        mode_parts.append("Verify")

    ui = ProgressUI(stages, verbose=args.verbose)
    ui.print_banner(" + ".join(mode_parts))

    LOG_FILE.parent.mkdir(parents=True, exist_ok=True)
    handlers = [
        (0, do_engine, "ข้าม (--fast ใช้ Engine เดิม)", stage_deps),
        (1, do_engine, "ข้าม (--fast ใช้ Engine เดิม)", stage_engine),
        (2, do_desktop, "ข้าม (--engine-only)", stage_desktop),
        (3, do_verify, "ข้าม (--no-verify)", stage_verify),
    ]

    with LOG_FILE.open("w", encoding="utf-8") as log_fp:
        ui.start_ticker()
        try:
            for idx, enabled, skip_msg, fn in handlers:
                if not enabled:
                    ui.skip_stage(idx, skip_msg)
                    continue

                ui.begin_stage(idx)
                ok, note, tail = fn(ui, log_fp)
                elapsed_stage = ui.finish_stage(idx, ok, note)
                if not ok:
                    ui.stop_ticker()
                    if tail:
                        print(f"{C.RED}╭─ รายละเอียดข้อผิดพลาด (20 บรรทัดล่าสุด) ──────────────────────────{C.RESET}")
                        for line in tail[-20:]:
                            print(f"{C.RED}│{C.RESET} {C.DIM}{line}{C.RESET}")
                        print(f"{C.RED}╰───────────────────────────────────────────────────────────────────{C.RESET}")
                    print(f"{C.GRAY}บันทึกเต็มอยู่ที่: {LOG_FILE}{C.RESET}\n")
                    if not args.no_pause:
                        wait_any_key_to_exit()
                    return 1
                key = stages[idx].key
                timings[key] = round(0.5 * timings[key] + 0.5 * max(0.5, elapsed_stage), 2)
        finally:
            ui.stop_ticker()

    save_timings(timings)

    total_elapsed = time.monotonic() - ui.start_time
    bar_full = render_bar(100.0, width=26)
    line = "─" * 62
    print(f"{C.GREEN}╭{line}{C.RESET}")
    print(
        f"{C.GREEN}│{C.RESET}  {C.BOLD}{C.GREEN}✓ บิลด์สำเร็จทั้งหมด 100.0%!{C.RESET}"
        f"  {C.DIM}(ใช้เวลารวม {fmt_time(total_elapsed)}){C.RESET}"
    )
    print(f"{C.GREEN}│{C.RESET}  {bar_full} {C.BOLD}{C.GREEN}100.0%{C.RESET} {C.GRAY}(เหลือ 0.0% · 00:00){C.RESET}")
    print(f"{C.GREEN}├{line}{C.RESET}")

    engine_exe = PROJECT_ROOT / "bin" / "pststream.exe"
    desktop_exe = PROJECT_ROOT / "dist" / "PST2EML" / "PST2EML.exe"
    if engine_exe.is_file():
        print(
            f"{C.GREEN}│{C.RESET}  {C.CYAN}Engine     :{C.RESET} "
            f"{C.WHITE}bin\\pststream.exe{C.RESET} "
            f"{C.YELLOW}({fmt_size(engine_exe.stat().st_size)}){C.RESET}"
        )
    if desktop_exe.is_file():
        print(
            f"{C.GREEN}│{C.RESET}  {C.MAGENTA}Desktop App:{C.RESET} "
            f"{C.WHITE}dist\\PST2EML\\PST2EML.exe{C.RESET} "
            f"{C.YELLOW}({fmt_size(desktop_exe.stat().st_size)}){C.RESET}"
        )
    print(f"{C.GREEN}╰{line}{C.RESET}")
    print()
    if not args.no_pause:
        wait_any_key_to_exit()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))