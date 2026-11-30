"""PSTStream Desktop App — OpenCode.ai/th aesthetic (Operate mode, warm monochrome, hairline grid)."""

from __future__ import annotations

import os
import sys
import threading
import time

from PyQt5.QtCore import QObject, Qt, QTimer, pyqtSignal
from PyQt5.QtGui import QDoubleValidator, QKeySequence
from PyQt5.QtWidgets import (
    QApplication,
    QCheckBox,
    QFileDialog,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QScrollArea,
    QShortcut,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

from desktop.engine_runner import ConvertOptions, EngineRunner, find_engine_binary
from desktop.theme import (
    DARK_THEME,
    LIGHT_THEME,
    ThemePalette,
    build_qss,
    load_bundled_fonts,
    make_mono_font,
    make_ui_font,
    make_vector_icon,
)
from desktop.widgets import (
    ElidedLabel,
    OpenCodeCheckBox,
    PartRowWidget,
    PrecisionProgressBar,
    PstDropZone,
    SegmentedControl,
    StatusDot,
    WorkerStepper,
    h_hairline,
    v_hairline,
)


def fmt_bytes(n: int | float) -> str:
    n = float(max(0, n))
    if n >= 1024 ** 3:
        return f"{n / (1024 ** 3):.2f} GB"
    if n >= 1024 ** 2:
        return f"{n / (1024 ** 2):.1f} MB"
    if n >= 1024:
        return f"{n / 1024:.0f} KB"
    return f"{int(n)} B"


def fmt_duration(sec: float) -> str:
    if sec < 0:
        return "--:--"
    s = int(sec)
    h, rem = divmod(s, 3600)
    m, s = divmod(rem, 60)
    if h > 0:
        return f"{h:d}:{m:02d}:{s:02d}"
    return f"{m:02d}:{s:02d}"


class EventBridge(QObject):
    engine_event = pyqtSignal(dict)
    finished = pyqtSignal(int)


class MainWindow(QMainWindow):
    SPEED_PRESETS = [
        ("Store L0", 0, "ไม่บีบอัด — เร็วสุดเท่าความเร็วดิสก์ เหมาะกับงานด่วนหรือไฟล์แนบที่บีบมาแล้ว"),
        ("Fast L1", 1, "แนะนำ — บีบอัดด้วย SIMD libdeflate เร็วกว่า zlib เดิม 3–5x ขนาดไฟล์กำลังดี"),
        ("Balanced L3", 3, "สมดุล — ลดขนาดเพิ่มอีกเล็กน้อย ใช้เวลาบีบอัดเพิ่มขึ้นปานกลาง"),
        ("Compact L6", 6, "ไฟล์เล็กสุด — เน้นประหยัดพื้นที่ปลายทาง ใช้ CPU มากขึ้น"),
    ]

    def __init__(self, initial_theme: str = "dark") -> None:
        super().__init__()
        load_bundled_fonts()

        self._theme: ThemePalette = LIGHT_THEME if initial_theme == "light" else DARK_THEME
        self.setWindowTitle("pststream — High-Speed PST to ZIP64")
        self.setMinimumSize(920, 580)
        self.resize(980, 620)
        self.setAcceptDrops(True)

        self._runner = EngineRunner()
        self._bridge = EventBridge()
        self._bridge.engine_event.connect(self._on_engine_event)
        self._bridge.finished.connect(self._on_finished)

        self._pst_path = ""
        self._running = False
        self._engine_ready = False
        self._start_time = 0.0
        self._last_eta = -1.0
        self._last_output_dir = ""
        self._part_rows: list[PartRowWidget] = []

        self._elapsed_timer = QTimer(self)
        self._elapsed_timer.setInterval(500)
        self._elapsed_timer.timeout.connect(self._tick_elapsed)

        self._build_ui()
        self._setup_shortcuts()
        self._apply_theme(self._theme)
        self._check_engine_ready()

    # ------------------------------------------------------------------
    # Layout Construction (Architectural 2-Zone Hairline Grid)
    # ------------------------------------------------------------------
    def _build_ui(self) -> None:
        root = QWidget()
        root.setObjectName("MainRoot")
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        # ---- Top Command Bar (52px) ----
        top_bar = QWidget()
        top_bar.setObjectName("TopBar")
        top_bar.setFixedHeight(52)
        tb_lay = QHBoxLayout(top_bar)
        tb_lay.setContentsMargins(22, 0, 18, 0)
        tb_lay.setSpacing(10)

        # Split-weight OpenCode-style monospace wordmark: pst + stream
        brand_row = QHBoxLayout()
        brand_row.setSpacing(0)
        wm_muted = QLabel("pst")
        wm_muted.setObjectName("WordmarkMuted")
        wm_strong = QLabel("stream")
        wm_strong.setObjectName("WordmarkStrong")
        brand_row.addWidget(wm_muted)
        brand_row.addWidget(wm_strong)

        ver_tag = QLabel("v1.0  ·  libpst + libdeflate")
        ver_tag.setObjectName("VersionTag")
        ver_tag.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Fixed)

        tb_lay.addLayout(brand_row)
        tb_lay.addSpacing(4)
        tb_lay.addWidget(ver_tag, 0, Qt.AlignVCenter)
        tb_lay.addStretch(1)

        # Engine status indicator
        self.engine_dot = StatusDot("#3fb950")
        self.engine_lbl = QLabel("Engine พร้อม")
        self.engine_lbl.setObjectName("MonoMuted")

        self.btn_theme = QPushButton("โหมดสว่าง")
        self.btn_theme.setObjectName("GhostBtn")
        self.btn_theme.setCursor(Qt.PointingHandCursor)
        self.btn_theme.clicked.connect(self._toggle_theme)

        tb_lay.addWidget(self.engine_dot, 0, Qt.AlignVCenter)
        tb_lay.addWidget(self.engine_lbl, 0, Qt.AlignVCenter)
        tb_lay.addSpacing(8)
        tb_lay.addWidget(self.btn_theme, 0, Qt.AlignVCenter)

        outer.addWidget(top_bar)
        outer.addWidget(h_hairline())

        # ---- Main Split Workspace ----
        body = QHBoxLayout()
        body.setContentsMargins(0, 0, 0, 0)
        body.setSpacing(0)

        left_pane = self._build_left_pane()
        right_rail = self._build_right_rail()

        body.addWidget(left_pane, 54)
        body.addWidget(v_hairline())
        body.addWidget(right_rail, 46)
        outer.addLayout(body, 1)

    def _build_left_pane(self) -> QWidget:
        pane = QWidget()
        pane.setObjectName("LeftPane")
        lay = QVBoxLayout(pane)
        lay.setContentsMargins(24, 22, 24, 22)
        lay.setSpacing(18)

        # 1. Source PST Drop Zone
        src_block = QVBoxLayout()
        src_block.setSpacing(7)
        lbl_src = QLabel("ไฟล์ต้นทาง (.pst)")
        lbl_src.setObjectName("FieldLabel")
        self.drop_zone = PstDropZone()
        self.drop_zone.browse_requested.connect(self._browse_pst)
        self.drop_zone.file_dropped.connect(self._select_pst_path)
        src_block.addWidget(lbl_src)
        src_block.addWidget(self.drop_zone)
        lay.addLayout(src_block)

        # 2. Destination Folder
        dst_block = QVBoxLayout()
        dst_block.setSpacing(7)
        lbl_dst = QLabel("โฟลเดอร์ปลายทาง (Output)")
        lbl_dst.setObjectName("FieldLabel")
        dst_row = QHBoxLayout()
        dst_row.setSpacing(8)
        self.out_edit = QLineEdit()
        self.out_edit.setPlaceholderText("เลือกโฟลเดอร์สำหรับบันทึกไฟล์ .zip แบ่งพาร์ต...")
        self.btn_browse_out = QPushButton("เลือกโฟลเดอร์")
        self.btn_browse_out.setObjectName("SecondaryBtn")
        self.btn_browse_out.setCursor(Qt.PointingHandCursor)
        self.btn_browse_out.clicked.connect(self._browse_output)
        dst_row.addWidget(self.out_edit, 1)
        dst_row.addWidget(self.btn_browse_out)
        dst_block.addWidget(lbl_dst)
        dst_block.addLayout(dst_row)
        lay.addLayout(dst_block)

        lay.addWidget(h_hairline())

        # 3. Compression Speed Segmented Bar (OpenCode signature control)
        speed_block = QVBoxLayout()
        speed_block.setSpacing(7)
        lbl_speed = QLabel("โหมดความเร็วและระดับการบีบอัด")
        lbl_speed.setObjectName("FieldLabel")
        self.speed_seg = SegmentedControl([(p[0], p[1]) for p in self.SPEED_PRESETS])
        self.speed_seg.set_index(1)  # Default Fast L1
        self.speed_seg.changed.connect(self._on_speed_preset_changed)
        self.speed_desc_lbl = QLabel(self.SPEED_PRESETS[1][2])
        self.speed_desc_lbl.setObjectName("HelperText")
        self.speed_desc_lbl.setWordWrap(True)
        speed_block.addWidget(lbl_speed)
        speed_block.addWidget(self.speed_seg)
        speed_block.addWidget(self.speed_desc_lbl)
        lay.addLayout(speed_block)

        # 4. Split Size & Concurrency Row
        tuning_row = QHBoxLayout()
        tuning_row.setSpacing(16)

        size_col = QVBoxLayout()
        size_col.setSpacing(7)
        lbl_size = QLabel("ขนาดสูงสุดต่อไฟล์ ZIP")
        lbl_size.setObjectName("FieldLabel")
        size_inputs = QHBoxLayout()
        size_inputs.setSpacing(6)
        self.size_edit = QLineEdit("10")
        self.size_edit.setFixedHeight(35)
        self.size_edit.setAlignment(Qt.AlignRight | Qt.AlignVCenter)
        validator = QDoubleValidator(0.01, 10240.0, 2)
        validator.setNotation(QDoubleValidator.StandardNotation)
        self.size_edit.setValidator(validator)
        self.unit_seg = SegmentedControl([("GB", "GB"), ("MB", "MB")])
        self.unit_seg.setFixedWidth(104)
        self.unit_seg.setFixedHeight(35)
        size_inputs.addWidget(self.size_edit, 1)
        size_inputs.addWidget(self.unit_seg)
        size_col.addWidget(lbl_size)
        size_col.addLayout(size_inputs)

        workers_col = QVBoxLayout()
        workers_col.setSpacing(7)
        lbl_workers = QLabel("CPU Workers (ขนาน)")
        lbl_workers.setObjectName("FieldLabel")
        self.worker_stepper = WorkerStepper(max_workers=32)
        workers_col.addWidget(lbl_workers)
        workers_col.addWidget(self.worker_stepper)

        tuning_row.addLayout(size_col, 3)
        tuning_row.addLayout(workers_col, 2)
        lay.addLayout(tuning_row)

        # 5. Quiet Options Row
        opt_row = QHBoxLayout()
        opt_row.setSpacing(20)
        self.chk_deleted = OpenCodeCheckBox("รวม Deleted Items")
        self.chk_ordered = OpenCodeCheckBox("เรียงไฟล์ตามลำดับเป๊ะ")
        self.chk_utf8 = OpenCodeCheckBox("บังคับ UTF-8")
        opt_row.addWidget(self.chk_deleted)
        opt_row.addWidget(self.chk_ordered)
        opt_row.addWidget(self.chk_utf8)
        opt_row.addStretch(1)
        lay.addLayout(opt_row)

        lay.addStretch(1)

        # 6. Primary Action Footer
        action_row = QHBoxLayout()
        action_row.setSpacing(10)
        self.btn_start = QPushButton("เริ่มแปลงและบีบอัด (PST → ZIP64)")
        self.btn_start.setObjectName("PrimaryCta")
        self.btn_start.setCursor(Qt.PointingHandCursor)
        self.btn_start.clicked.connect(self._start_convert)

        self.btn_cancel = QPushButton("ยกเลิก")
        self.btn_cancel.setObjectName("DangerBtn")
        self.btn_cancel.setCursor(Qt.PointingHandCursor)
        self.btn_cancel.setVisible(False)
        self.btn_cancel.clicked.connect(self._cancel_convert)

        action_row.addWidget(self.btn_start, 1)
        action_row.addWidget(self.btn_cancel)
        lay.addLayout(action_row)

        return pane

    def _build_right_rail(self) -> QWidget:
        rail = QWidget()
        rail.setObjectName("RightRail")
        lay = QVBoxLayout(rail)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(0)

        # ---- Live Progress Header Section ----
        prog_sec = QWidget()
        prog_sec.setObjectName("TransparentBox")
        p_lay = QVBoxLayout(prog_sec)
        p_lay.setContentsMargins(22, 22, 22, 18)
        p_lay.setSpacing(12)

        status_row = QHBoxLayout()
        status_row.setSpacing(8)
        self.state_dot = StatusDot("#8e8585")
        self.status_lbl = QLabel("รอเลือกไฟล์ PST")
        self.status_lbl.setObjectName("StatusText")
        status_row.addWidget(self.state_dot)
        status_row.addWidget(self.status_lbl, 1)
        p_lay.addLayout(status_row)

        # Hero percentage + item counter on one tight baseline
        pct_row = QHBoxLayout()
        pct_row.setSpacing(10)
        self.pct_lbl = QLabel("0.0%")
        self.pct_lbl.setObjectName("MonoLarge")
        self.items_lbl = QLabel("0 / 0 รายการ")
        self.items_lbl.setObjectName("MonoMuted")
        self.items_lbl.setAlignment(Qt.AlignRight | Qt.AlignBottom)
        pct_row.addWidget(self.pct_lbl)
        pct_row.addStretch(1)
        pct_row.addWidget(self.items_lbl, 0, Qt.AlignBottom)
        p_lay.addLayout(pct_row)

        self.progress_bar = PrecisionProgressBar()
        p_lay.addWidget(self.progress_bar)

        self.timer_lbl = QLabel("เวลา 00:00  ·  เหลือประมาณ --:--")
        self.timer_lbl.setObjectName("MonoMuted")
        p_lay.addWidget(self.timer_lbl)

        lay.addWidget(prog_sec)
        lay.addWidget(h_hairline())

        # ---- 2x2 Flat Hairline Telemetry Grid (NO nested cards) ----
        grid_wrap = QWidget()
        grid_wrap.setObjectName("TransparentBox")
        grid = QGridLayout(grid_wrap)
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setSpacing(0)

        c_speed, self.val_speed, _ = self._make_telemetry_cell("ความเร็วประมวลผล", "0.0 MB/s")
        c_size,  self.val_sizes, self.val_ratio = self._make_telemetry_cell("ขนาดข้อมูล → ZIP", "—", with_sub=True)
        c_part,  self.val_part, _  = self._make_telemetry_cell("พาร์ตปัจจุบัน", "—")
        c_work,  self.val_work, _  = self._make_telemetry_cell("เวิร์กเกอร์", f"Auto ({min(8, os.cpu_count() or 4)})")

        grid.addWidget(c_speed, 0, 0)
        grid.addWidget(v_hairline(), 0, 1)
        grid.addWidget(c_size, 0, 2)
        grid.addWidget(h_hairline(), 1, 0, 1, 3)
        grid.addWidget(c_part, 2, 0)
        grid.addWidget(v_hairline(), 2, 1)
        grid.addWidget(c_work, 2, 2)
        grid.setColumnStretch(0, 1)
        grid.setColumnStretch(2, 1)

        lay.addWidget(grid_wrap)
        lay.addWidget(h_hairline())

        # ---- Completed ZIP Parts Stream ----
        parts_sec = QWidget()
        parts_sec.setObjectName("TransparentBox")
        ps_lay = QVBoxLayout(parts_sec)
        ps_lay.setContentsMargins(22, 14, 18, 12)
        ps_lay.setSpacing(8)

        parts_hdr = QHBoxLayout()
        lbl_parts = QLabel("ไฟล์ ZIP ที่สร้างเสร็จ")
        lbl_parts.setObjectName("FieldLabel")
        self.parts_count_lbl = QLabel("0 พาร์ต")
        self.parts_count_lbl.setObjectName("MonoMuted")
        parts_hdr.addWidget(lbl_parts)
        parts_hdr.addStretch(1)
        parts_hdr.addWidget(self.parts_count_lbl)
        ps_lay.addLayout(parts_hdr)

        self.parts_scroll = QScrollArea()
        self.parts_scroll.setWidgetResizable(True)
        self.parts_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self._parts_container = QWidget()
        self._parts_container.setObjectName("TransparentBox")
        self._parts_lay = QVBoxLayout(self._parts_container)
        self._parts_lay.setContentsMargins(0, 0, 0, 0)
        self._parts_lay.setSpacing(0)

        self.empty_parts_lbl = QLabel(
            "เมื่อเริ่มแปลง ไฟล์ .zip แต่ละพาร์ตที่เขียนเสร็จ\n"
            "จะปรากฏที่นี่แบบเรียลไทม์ โดยไม่สร้างไฟล์ชั่วคราวลงดิสก์"
        )
        self.empty_parts_lbl.setObjectName("HelperText")
        self.empty_parts_lbl.setWordWrap(True)
        self._parts_lay.addWidget(self.empty_parts_lbl)
        self._parts_lay.addStretch(1)

        self.parts_scroll.setWidget(self._parts_container)
        ps_lay.addWidget(self.parts_scroll, 1)

        lay.addWidget(parts_sec, 1)
        lay.addWidget(h_hairline())

        # ---- Bottom Current File + Open Folder Footer ----
        foot = QWidget()
        foot.setObjectName("TransparentBox")
        f_lay = QHBoxLayout(foot)
        f_lay.setContentsMargins(22, 10, 18, 10)
        f_lay.setSpacing(10)

        self.cur_file_lbl = ElidedLabel("พร้อมรับคำสั่ง", Qt.ElideMiddle)
        self.cur_file_lbl.setObjectName("MonoMuted")
        self.cur_file_lbl.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)

        self.btn_open_out = QPushButton("เปิดโฟลเดอร์")
        self.btn_open_out.setObjectName("OpenOutBtn")
        self.btn_open_out.setCursor(Qt.PointingHandCursor)
        self.btn_open_out.setVisible(False)
        self.btn_open_out.clicked.connect(self._open_output_folder)

        f_lay.addWidget(self.cur_file_lbl, 1)
        f_lay.addWidget(self.btn_open_out)
        lay.addWidget(foot)

        return rail

    def _make_telemetry_cell(self, caption: str, initial: str, with_sub: bool = False):
        cell = QWidget()
        cell.setObjectName("TelemetryCell")
        v = QVBoxLayout(cell)
        v.setContentsMargins(20, 12, 14, 12)
        v.setSpacing(2)
        c = QLabel(caption)
        c.setObjectName("HelperText")
        val = QLabel(initial)
        val.setObjectName("MonoValue")
        v.addWidget(c)
        v.addWidget(val)
        sub = None
        if with_sub:
            sub = QLabel("")
            sub.setObjectName("MonoMuted")
            sub.setVisible(False)
            v.addWidget(sub)
        return cell, val, sub

    def _setup_shortcuts(self) -> None:
        QShortcut(QKeySequence("Ctrl+O"), self, activated=self._browse_pst)

    # ------------------------------------------------------------------
    # Theme Switching (Dark Espresso <-> Light Paper)
    # ------------------------------------------------------------------
    def _apply_theme(self, theme: ThemePalette) -> None:
        self._theme = theme
        app = QApplication.instance()
        if app is not None:
            app.setStyleSheet(build_qss(theme))

        if theme.name == "dark":
            self.btn_theme.setText("โหมดสว่าง")
            self.btn_theme.setIcon(make_vector_icon("sun", theme.fg_secondary, 14))
        else:
            self.btn_theme.setText("โหมดมืด")
            self.btn_theme.setIcon(make_vector_icon("moon", theme.fg_secondary, 14))

        self.btn_browse_out.setIcon(make_vector_icon("folder", theme.fg_secondary, 14))
        self.btn_open_out.setIcon(make_vector_icon("arrow_out", theme.fg, 14))
        self.drop_zone.apply_theme(theme)
        self.worker_stepper.apply_theme(theme)
        self.progress_bar.apply_theme(theme)
        self.chk_deleted.apply_theme(theme)
        self.chk_ordered.apply_theme(theme)
        self.chk_utf8.apply_theme(theme)
        for row in self._part_rows:
            row.apply_theme(theme)
        self._refresh_engine_indicator()

    def _toggle_theme(self) -> None:
        self._apply_theme(LIGHT_THEME if self._theme.name == "dark" else DARK_THEME)

    # ------------------------------------------------------------------
    # Engine Status & File Selection
    # ------------------------------------------------------------------
    def _check_engine_ready(self) -> None:
        self._engine_ready = os.path.isfile(find_engine_binary())
        self._refresh_engine_indicator()

    def _refresh_engine_indicator(self) -> None:
        if self._engine_ready:
            self.engine_dot.set_color(self._theme.ok)
            self.engine_lbl.setText("pststream พร้อม")
        else:
            self.engine_dot.set_color(self._theme.err)
            self.engine_lbl.setText("ไม่พบ bin/pststream.exe")

    def _on_speed_preset_changed(self, idx: int) -> None:
        self.speed_desc_lbl.setText(self.SPEED_PRESETS[idx][2])

    def _browse_pst(self) -> None:
        if self._running:
            return
        path, _ = QFileDialog.getOpenFileName(
            self, "เลือกไฟล์ Outlook PST", "", "Outlook PST Files (*.pst);;All Files (*.*)"
        )
        if path:
            self._select_pst_path(path)

    def _select_pst_path(self, path: str) -> None:
        path = os.path.normpath(path.strip())
        if not path or not os.path.isfile(path):
            return
        self._pst_path = path
        size_txt = fmt_bytes(os.path.getsize(path))
        self.drop_zone.set_file(path, size_txt)
        if not self.out_edit.text().strip():
            stem = os.path.splitext(os.path.basename(path))[0]
            self.out_edit.setText(os.path.join(os.path.dirname(path), f"{stem}_zip"))
        if not self._running:
            self._set_status("พร้อมเริ่มแปลงไฟล์", "normal", self._theme.ok)

    def _browse_output(self) -> None:
        if self._running:
            return
        folder = QFileDialog.getExistingDirectory(self, "เลือกโฟลเดอร์ปลายทาง")
        if folder:
            self.out_edit.setText(os.path.normpath(folder))

    # Window-wide drag & drop fallback
    def dragEnterEvent(self, event) -> None:
        if not self._running and event.mimeData().hasUrls():
            for url in event.mimeData().urls():
                if url.toLocalFile().lower().endswith(".pst"):
                    event.acceptProposedAction()
                    return

    def dropEvent(self, event) -> None:
        if self._running:
            return
        for url in event.mimeData().urls():
            p = url.toLocalFile()
            if p.lower().endswith(".pst"):
                self._select_pst_path(p)
                break

    # ------------------------------------------------------------------
    # Conversion Execution & Telemetry
    # ------------------------------------------------------------------
    def _set_status(self, text: str, kind: str, dot_color: str) -> None:
        self.state_dot.set_color(dot_color)
        self.status_lbl.setText(text)
        obj = {"ok": "StatusTextOk", "error": "StatusTextError"}.get(kind, "StatusText")
        self.status_lbl.setObjectName(obj)
        self.status_lbl.style().unpolish(self.status_lbl)
        self.status_lbl.style().polish(self.status_lbl)

    def _clear_parts_list(self) -> None:
        for r in self._part_rows:
            self._parts_lay.removeWidget(r)
            r.deleteLater()
        self._part_rows.clear()
        self.empty_parts_lbl.setVisible(True)
        self.parts_count_lbl.setText("0 พาร์ต")

    def _append_part_row(self, filename: str, entries: int, zip_bytes: int) -> None:
        self.empty_parts_lbl.setVisible(False)
        row = PartRowWidget(filename, entries, fmt_bytes(zip_bytes), self._theme)
        # Insert above trailing stretch
        self._parts_lay.insertWidget(self._parts_lay.count() - 1, row)
        self._part_rows.append(row)
        self.parts_count_lbl.setText(f"{len(self._part_rows)} พาร์ต")

    def _set_controls_enabled(self, enabled: bool) -> None:
        self.drop_zone.set_interactive(enabled)
        self.out_edit.setEnabled(enabled)
        self.btn_browse_out.setEnabled(enabled)
        self.speed_seg.set_enabled_all(enabled)
        self.size_edit.setEnabled(enabled)
        self.unit_seg.set_enabled_all(enabled)
        self.worker_stepper.set_enabled_all(enabled)
        self.chk_deleted.setEnabled(enabled)
        self.chk_ordered.setEnabled(enabled)
        self.chk_utf8.setEnabled(enabled)
        self.btn_start.setEnabled(enabled)
        self.btn_cancel.setVisible(not enabled)
        self.btn_cancel.setEnabled(not enabled)

    def _start_convert(self) -> None:
        if not self._pst_path or not os.path.isfile(self._pst_path):
            QMessageBox.warning(self, "ยังไม่ได้เลือกไฟล์ PST", "กรุณาลากไฟล์ .pst มาวาง หรือคลิกเลือกไฟล์ก่อนเริ่มทำงาน")
            return

        out_dir = self.out_edit.text().strip()
        if not out_dir:
            QMessageBox.warning(self, "ยังไม่ได้เลือกโฟลเดอร์ปลายทาง", "กรุณาระบุโฟลเดอร์สำหรับเก็บไฟล์ .zip")
            return

        try:
            size_val = float(self.size_edit.text().strip())
            if size_val <= 0:
                raise ValueError
        except ValueError:
            QMessageBox.warning(self, "ขนาดพาร์ตไม่ถูกต้อง", "กรุณาระบุขนาดสูงสุดต่อไฟล์ ZIP มากกว่า 0")
            return

        unit = self.unit_seg.current_value()
        mult = (1024 ** 3) if unit == "GB" else (1024 ** 2)
        max_part_bytes = max(1024 * 1024, int(size_val * mult))
        level = int(self.speed_seg.current_value())
        workers = self.worker_stepper.value()

        opts = ConvertOptions(
            input_pst=self._pst_path,
            output_dir=out_dir,
            base_name=os.path.splitext(os.path.basename(self._pst_path))[0],
            max_part_bytes=max_part_bytes,
            level=level,
            workers=workers,
            include_deleted=self.chk_deleted.isChecked(),
            ordered=self.chk_ordered.isChecked(),
            prefer_utf8=self.chk_utf8.isChecked(),
        )

        self._running = True
        self._start_time = time.monotonic()
        self._last_eta = -1.0
        self._last_output_dir = out_dir
        self._clear_parts_list()
        self._set_controls_enabled(False)
        self.btn_start.setText("กำลังแปลงและบีบอัด...")
        self.btn_open_out.setVisible(False)

        self._set_status("กำลังสแกนโครงสร้างโฟลเดอร์ใน PST...", "normal", self._theme.warn)
        self.pct_lbl.setText("0.0%")
        self.items_lbl.setText("กำลังนับรายการ...")
        self.val_speed.setText("—")
        self.val_sizes.setText("—")
        self.val_ratio.setVisible(False)
        self.val_part.setText("Part 1")
        self.val_work.setText(f"{workers} cores" if workers else f"Auto ({min(8, os.cpu_count() or 4)})")
        self.cur_file_lbl.setText("กำลังเปิดไฟล์ PST...")
        self.progress_bar.apply_theme(self._theme)
        self.progress_bar.set_indeterminate(True)
        self._elapsed_timer.start()

        self._runner = EngineRunner()

        def _bg() -> None:
            rc = self._runner.run(opts, lambda ev: self._bridge.engine_event.emit(ev))
            self._bridge.finished.emit(rc)

        threading.Thread(target=_bg, daemon=True).start()

    def _cancel_convert(self) -> None:
        if not self._running:
            return
        self.btn_cancel.setEnabled(False)
        self._set_status("กำลังยกเลิกและปิด Worker ทั้งหมด...", "error", self._theme.err)
        threading.Thread(target=self._runner.cancel, daemon=True).start()

    def _open_output_folder(self) -> None:
        if self._last_output_dir and os.path.isdir(self._last_output_dir):
            if sys.platform == "win32":
                os.startfile(self._last_output_dir)

    def _tick_elapsed(self) -> None:
        if not self._running:
            return
        elapsed = time.monotonic() - self._start_time
        self.timer_lbl.setText(
            f"เวลา {fmt_duration(elapsed)}  ·  เหลือประมาณ {fmt_duration(self._last_eta)}"
        )

    def _on_engine_event(self, ev: dict) -> None:
        etype = ev.get("type")
        if etype == "meta":
            total = int(ev.get("total_items", 0))
            workers = int(ev.get("workers", 1))
            self.progress_bar.set_fraction(0.0)
            self._set_status("กำลังสตรีม PST → ZIP64", "normal", self._theme.ok)
            self.items_lbl.setText(f"0 / {total:,} รายการ")
            self.val_work.setText(f"{workers} worker" + ("s" if workers > 1 else ""))

        elif etype == "progress":
            done = int(ev.get("items_done", 0))
            skipped = int(ev.get("items_skipped", 0))
            total = int(ev.get("items_total", 0))
            raw_b = int(ev.get("raw_bytes", 0))
            zip_b = int(ev.get("zip_bytes", 0))
            part = int(ev.get("current_part", 1))
            speed = float(ev.get("speed_mb_s", 0.0))
            self._last_eta = float(ev.get("eta_sec", -1.0))
            cur_file = str(ev.get("current_file", ""))

            processed = done + skipped
            frac = (processed / total) if total > 0 else 0.0
            self.progress_bar.set_fraction(frac)
            self.pct_lbl.setText(f"{min(100.0, frac * 100.0):.1f}%")
            self.items_lbl.setText(f"{done:,} / {total:,} รายการ")
            self.val_speed.setText(f"{speed:.1f} MB/s")
            ratio = (100.0 * zip_b / raw_b) if raw_b > 0 else 0.0
            self.val_sizes.setText(f"{fmt_bytes(raw_b)} → {fmt_bytes(zip_b)}")
            self.val_ratio.setText(f"อัตราส่วน {ratio:.0f}% (ประหยัด {max(0.0, 100.0 - ratio):.0f}%)")
            self.val_ratio.setVisible(raw_b > 0)
            self.val_part.setText(f"Part {part}")
            if cur_file:
                self.cur_file_lbl.setText(cur_file)
                self.cur_file_lbl.setToolTip(cur_file)

            elapsed = time.monotonic() - self._start_time
            self.timer_lbl.setText(
                f"เวลา {fmt_duration(elapsed)}  ·  เหลือประมาณ {fmt_duration(self._last_eta)}"
            )

        elif etype == "part_done":
            self._append_part_row(
                str(ev.get("file", "")),
                int(ev.get("entries", 0)),
                int(ev.get("zip_bytes", 0)),
            )

        elif etype == "done":
            parts = int(ev.get("parts", 0))
            written = int(ev.get("items_written", 0))
            raw_b = int(ev.get("raw_bytes", 0))
            zip_b = int(ev.get("zip_bytes", 0))
            elapsed = float(ev.get("elapsed_sec", 0.0))
            avg_speed = (raw_b / (1024 * 1024) / elapsed) if elapsed > 0.01 else 0.0

            self.progress_bar.apply_theme(self._theme, accent_override=self._theme.ok)
            self.progress_bar.set_fraction(1.0)
            self.pct_lbl.setText("100.0%")
            self.items_lbl.setText(f"{written:,} รายการเสร็จสมบูรณ์")
            self._set_status(f"เสร็จสมบูรณ์ — สร้าง {parts} ไฟล์ ZIP ({fmt_bytes(zip_b)})", "ok", self._theme.ok)
            self.val_speed.setText(f"{avg_speed:.1f} MB/s")
            ratio = (100.0 * zip_b / raw_b) if raw_b > 0 else 0.0
            self.val_sizes.setText(f"{fmt_bytes(raw_b)} → {fmt_bytes(zip_b)}")
            self.val_ratio.setText(f"อัตราส่วน {ratio:.0f}% (ประหยัด {max(0.0, 100.0 - ratio):.0f}%)")
            self.val_ratio.setVisible(raw_b > 0)
            self.val_part.setText(f"{parts} พาร์ต")
            self.timer_lbl.setText(f"ใช้เวลาทั้งหมด {fmt_duration(elapsed)}")
            self.cur_file_lbl.setText(self._last_output_dir)
            self.btn_open_out.setVisible(True)

        elif etype == "cancelled":
            self.progress_bar.set_indeterminate(False)
            self._set_status("ยกเลิกการทำงานแล้ว (ลบไฟล์ค้างเรียบร้อย)", "error", self._theme.err)
            self.cur_file_lbl.setText("ยกเลิกโดยผู้ใช้")

        elif etype == "error":
            self.progress_bar.set_indeterminate(False)
            msg = str(ev.get("message", "Unknown error"))
            self._set_status("เกิดข้อผิดพลาดระหว่างแปลงไฟล์", "error", self._theme.err)
            self.cur_file_lbl.setText(msg.splitlines()[0])
            QMessageBox.critical(self, "Conversion Error", msg)

    def _on_finished(self, _rc: int) -> None:
        self._running = False
        self._elapsed_timer.stop()
        self.btn_start.setText("เริ่มแปลงและบีบอัด (PST → ZIP64)")
        self._set_controls_enabled(True)

    def closeEvent(self, event) -> None:
        if self._running:
            ans = QMessageBox.question(
                self,
                "ยืนยันการปิดโปรแกรม",
                "กำลังแปลงไฟล์ PST อยู่ ต้องการยกเลิกและปิดโปรแกรมใช่หรือไม่?",
                QMessageBox.Yes | QMessageBox.No,
                QMessageBox.No,
            )
            if ans != QMessageBox.Yes:
                event.ignore()
                return
            self._runner.cancel()
        event.accept()


def main() -> None:
    QApplication.setAttribute(Qt.AA_EnableHighDpiScaling, True)
    QApplication.setAttribute(Qt.AA_UseHighDpiPixmaps, True)
    app = QApplication(sys.argv)
    ui_font, _ = load_bundled_fonts()
    app.setFont(make_ui_font(10))
    win = MainWindow(initial_theme="dark")
    win.show()
    sys.exit(app.exec_())


if __name__ == "__main__":
    main()
