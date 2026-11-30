"""Custom OpenCode-styled PyQt5 widgets (Zero emoji, flat hairline geometry, 4px radius)."""

from __future__ import annotations

import os
from typing import Sequence

from PyQt5.QtCore import QPointF, QRectF, Qt, QTimer, pyqtSignal
from PyQt5.QtGui import QColor, QDragEnterEvent, QDropEvent, QMouseEvent, QPainter, QPen
from PyQt5.QtWidgets import (
    QCheckBox,
    QFrame,
    QHBoxLayout,
    QLabel,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

from desktop.theme import DARK_THEME, ThemePalette, make_mono_font, make_ui_font, make_vector_icon, make_vector_pixmap


class OpenCodeCheckBox(QCheckBox):
    """Custom-painted checkbox with crisp 1.6px vector checkmark matching OpenCode theme."""

    def __init__(self, text: str, parent=None) -> None:
        super().__init__(text, parent)
        self._theme: ThemePalette = DARK_THEME
        self._hovered = False
        self.setCursor(Qt.PointingHandCursor)

    def apply_theme(self, theme: ThemePalette) -> None:
        self._theme = theme
        self.update()

    def enterEvent(self, event) -> None:
        self._hovered = True
        self.update()
        super().enterEvent(event)

    def leaveEvent(self, event) -> None:
        self._hovered = False
        self.update()
        super().leaveEvent(event)

    def paintEvent(self, _event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        t = self._theme
        box = 15.0
        y = (self.height() - box) / 2.0
        rect = QRectF(0.5, y, box, box)

        if self.isChecked():
            fill = QColor(t.cta_bg if self.isEnabled() else t.cta_disabled_bg)
            p.setPen(Qt.NoPen)
            p.setBrush(fill)
            p.drawRoundedRect(rect, 3.0, 3.0)
            pen = QPen(QColor(t.cta_fg if self.isEnabled() else t.fg_muted), 1.7, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin)
            p.setPen(pen)
            p.drawLine(QPointF(rect.left() + 3.6, rect.top() + 7.8), QPointF(rect.left() + 6.4, rect.top() + 10.6))
            p.drawLine(QPointF(rect.left() + 6.4, rect.top() + 10.6), QPointF(rect.left() + 11.6, rect.top() + 4.8))
        else:
            border_c = QColor(t.border_focus if self._hovered and self.isEnabled() else t.border_strong)
            p.setPen(QPen(border_c, 1.0))
            p.setBrush(QColor(t.bg_surface))
            p.drawRoundedRect(rect, 3.0, 3.0)

        text_c = QColor(t.fg if (self._hovered or self.isChecked()) and self.isEnabled() else (t.fg_secondary if self.isEnabled() else t.fg_muted))
        p.setPen(text_c)
        p.setFont(self.font())
        text_rect = QRectF(box + 8.0, 0.0, self.width() - box - 8.0, float(self.height()))
        p.drawText(text_rect, Qt.AlignVCenter | Qt.AlignLeft, self.text())
        p.end()


class ElidedLabel(QLabel):
    """Single-line label that elides smoothly with an ellipsis instead of clipping characters."""

    def __init__(self, text: str = "", mode: Qt.TextElideMode = Qt.ElideMiddle, parent=None) -> None:
        super().__init__(text, parent)
        self._full_text = text
        self._mode = mode

    def setText(self, text: str) -> None:
        self._full_text = text
        self._update_elided()

    def resizeEvent(self, event) -> None:
        super().resizeEvent(event)
        self._update_elided()

    def _update_elided(self) -> None:
        w = max(40, self.width() - 4)
        elided = self.fontMetrics().elidedText(self._full_text, self._mode, w)
        super().setText(elided)


def h_hairline() -> QFrame:
    line = QFrame()
    line.setObjectName("HairlineH")
    line.setFixedHeight(1)
    line.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
    return line


def v_hairline() -> QFrame:
    line = QFrame()
    line.setObjectName("HairlineV")
    line.setFixedWidth(1)
    line.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Expanding)
    return line


class StatusDot(QWidget):
    """Crisp 8px status indicator dot painted with antialiasing."""

    def __init__(self, color_hex: str = "#3fb950", parent=None) -> None:
        super().__init__(parent)
        self._color = QColor(color_hex)
        self.setFixedSize(10, 10)

    def set_color(self, color_hex: str) -> None:
        self._color = QColor(color_hex)
        self.update()

    def paintEvent(self, _event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        p.setPen(Qt.NoPen)
        p.setBrush(self._color)
        p.drawEllipse(QRectF(1.5, 1.5, 7.0, 7.0))
        p.end()


class SegmentedControl(QFrame):
    """OpenCode-style horizontal segmented bar (echoing `curl | npm | bun | brew`)."""

    changed = pyqtSignal(int)

    def __init__(self, items: Sequence[tuple[str, object]], parent=None) -> None:
        super().__init__(parent)
        self.setObjectName("SegmentedContainer")
        self._items = list(items)
        self._index = 0
        self._buttons: list[QPushButton] = []

        lay = QHBoxLayout(self)
        lay.setContentsMargins(3, 3, 3, 3)
        lay.setSpacing(2)

        for idx, (label, _val) in enumerate(self._items):
            btn = QPushButton(label)
            btn.setObjectName("SegItem")
            btn.setCursor(Qt.PointingHandCursor)
            btn.setFocusPolicy(Qt.StrongFocus)
            btn.clicked.connect(lambda _checked=False, i=idx: self.set_index(i))
            lay.addWidget(btn, 1)
            self._buttons.append(btn)

        self._sync_styles()

    def set_index(self, idx: int) -> None:
        if idx < 0 or idx >= len(self._items) or idx == self._index:
            return
        self._index = idx
        self._sync_styles()
        self.changed.emit(idx)

    def current_index(self) -> int:
        return self._index

    def current_value(self):
        return self._items[self._index][1]

    def set_enabled_all(self, enabled: bool) -> None:
        for b in self._buttons:
            b.setEnabled(enabled)

    def _sync_styles(self) -> None:
        for idx, b in enumerate(self._buttons):
            b.setProperty("active", "true" if idx == self._index else "false")
            b.style().unpolish(b)
            b.style().polish(b)


class WorkerStepper(QFrame):
    """Clean − / value / + worker count stepper (0 = Auto)."""

    changed = pyqtSignal(int)

    def __init__(self, max_workers: int = 32, parent=None) -> None:
        super().__init__(parent)
        self.setObjectName("StepperBox")
        self.setFixedHeight(35)
        self._value = 0
        self._max = max(1, max_workers)
        self._auto_cores = min(8, os.cpu_count() or 4)

        lay = QHBoxLayout(self)
        lay.setContentsMargins(3, 2, 3, 2)
        lay.setSpacing(2)

        self.btn_dec = QPushButton()
        self.btn_dec.setObjectName("StepperBtn")
        self.btn_dec.setFixedSize(28, 28)
        self.btn_dec.setCursor(Qt.PointingHandCursor)
        self.btn_dec.clicked.connect(self._dec)

        self.val_lbl = QLabel()
        self.val_lbl.setAlignment(Qt.AlignCenter)
        self.val_lbl.setFont(make_mono_font(9))
        self.val_lbl.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Preferred)

        self.btn_inc = QPushButton()
        self.btn_inc.setObjectName("StepperBtn")
        self.btn_inc.setFixedSize(28, 28)
        self.btn_inc.setCursor(Qt.PointingHandCursor)
        self.btn_inc.clicked.connect(self._inc)

        lay.addWidget(self.btn_dec)
        lay.addWidget(self.val_lbl, 1)
        lay.addWidget(self.btn_inc)
        self._refresh_text()

    def apply_theme(self, theme: ThemePalette) -> None:
        self.btn_dec.setIcon(make_vector_icon("minus", theme.fg_secondary, 14))
        self.btn_inc.setIcon(make_vector_icon("plus", theme.fg_secondary, 14))

    def value(self) -> int:
        return self._value

    def set_enabled_all(self, enabled: bool) -> None:
        self.btn_dec.setEnabled(enabled and self._value > 0)
        self.btn_inc.setEnabled(enabled and self._value < self._max)

    def _dec(self) -> None:
        if self._value > 0:
            self._value -= 1
            self._refresh_text()
            self.changed.emit(self._value)

    def _inc(self) -> None:
        if self._value < self._max:
            self._value += 1
            self._refresh_text()
            self.changed.emit(self._value)

    def _refresh_text(self) -> None:
        if self._value == 0:
            self.val_lbl.setText(f"Auto ({self._auto_cores})")
        else:
            self.val_lbl.setText(f"{self._value} core" + ("s" if self._value > 1 else ""))
        self.btn_dec.setEnabled(self._value > 0)
        self.btn_inc.setEnabled(self._value < self._max)


class PrecisionProgressBar(QWidget):
    """Razor-sharp 6px progress rail with smooth pulse animation during indexing."""

    def __init__(self, parent=None) -> None:
        super().__init__(parent)
        self.setFixedHeight(6)
        self._fraction = 0.0
        self._indeterminate = False
        self._phase = 0.0
        self._track = QColor("#292424")
        self._fill = QColor("#fdfcfc")

        self._anim = QTimer(self)
        self._anim.setInterval(24)
        self._anim.timeout.connect(self._tick)

    def apply_theme(self, theme: ThemePalette, accent_override: str | None = None) -> None:
        self._track = QColor(theme.track)
        self._fill = QColor(accent_override or theme.bar_fill)
        self.update()

    def set_indeterminate(self, active: bool) -> None:
        self._indeterminate = active
        if active:
            self._phase = 0.0
            self._anim.start()
        else:
            self._anim.stop()
        self.update()

    def set_fraction(self, frac: float) -> None:
        self._indeterminate = False
        self._anim.stop()
        self._fraction = max(0.0, min(1.0, frac))
        self.update()

    def _tick(self) -> None:
        self._phase = (self._phase + 0.022) % 1.35
        self.update()

    def paintEvent(self, _event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing, True)
        p.setPen(Qt.NoPen)

        w = float(self.width())
        h = float(self.height())
        r = 2.0

        p.setBrush(self._track)
        p.drawRoundedRect(QRectF(0, 0, w, h), r, r)

        p.setBrush(self._fill)
        if self._indeterminate:
            seg_w = w * 0.28
            x = (self._phase * (w + seg_w)) - seg_w
            x0 = max(0.0, x)
            x1 = min(w, x + seg_w)
            if x1 > x0:
                p.drawRoundedRect(QRectF(x0, 0, x1 - x0, h), r, r)
        elif self._fraction > 0.0:
            fw = max(4.0, w * self._fraction)
            p.drawRoundedRect(QRectF(0, 0, fw, h), r, r)
        p.end()


class PstDropZone(QFrame):
    """Interactive PST drop zone that transforms cleanly between empty and loaded states."""

    file_dropped = pyqtSignal(str)
    browse_requested = pyqtSignal()

    def __init__(self, parent=None) -> None:
        super().__init__(parent)
        self.setObjectName("DropZone")
        self.setAcceptDrops(True)
        self.setCursor(Qt.PointingHandCursor)
        self.setMinimumHeight(94)

        self._theme: ThemePalette | None = None
        self._path = ""
        self._enabled = True

        self._root_lay = QVBoxLayout(self)
        self._root_lay.setContentsMargins(16, 14, 16, 14)
        self._root_lay.setSpacing(0)

        # Empty state container
        self._empty_box = QWidget()
        self._empty_box.setObjectName("TransparentBox")
        e_lay = QHBoxLayout(self._empty_box)
        e_lay.setContentsMargins(0, 0, 0, 0)
        e_lay.setSpacing(14)

        self._empty_icon = QLabel()
        self._empty_icon.setFixedSize(28, 28)

        e_text = QVBoxLayout()
        e_text.setSpacing(3)
        self._empty_title = QLabel("ลากไฟล์ .pst มาวางที่นี่ หรือคลิกเพื่อเลือกไฟล์")
        self._empty_title.setFont(make_ui_font(10, 63))
        self._empty_sub = QLabel("รองรับไฟล์ PST ขนาดใหญ่กว่า 50 GB  ·  อ่านไฟล์ตรงไม่ต้องเปิด Outlook")
        self._empty_sub.setObjectName("HelperText")
        e_text.addWidget(self._empty_title)
        e_text.addWidget(self._empty_sub)

        e_lay.addWidget(self._empty_icon, 0, Qt.AlignVCenter)
        e_lay.addLayout(e_text, 1)

        # Loaded state container
        self._loaded_box = QWidget()
        self._loaded_box.setObjectName("TransparentBox")
        l_lay = QHBoxLayout(self._loaded_box)
        l_lay.setContentsMargins(0, 0, 0, 0)
        l_lay.setSpacing(12)

        self._loaded_icon = QLabel()
        self._loaded_icon.setFixedSize(24, 24)

        l_info = QVBoxLayout()
        l_info.setSpacing(4)
        top_row = QHBoxLayout()
        top_row.setSpacing(8)
        self._name_lbl = QLabel("")
        self._name_lbl.setObjectName("MonoValue")
        self._size_badge = QLabel("")
        self._size_badge.setObjectName("SizeBadge")
        self._size_badge.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Fixed)
        top_row.addWidget(self._name_lbl, 0, Qt.AlignVCenter)
        top_row.addWidget(self._size_badge, 0, Qt.AlignVCenter)
        top_row.addStretch(1)

        self._path_lbl = ElidedLabel("", Qt.ElideMiddle)
        self._path_lbl.setObjectName("MonoMuted")
        l_info.addLayout(top_row)
        l_info.addWidget(self._path_lbl)

        self._change_btn = QPushButton("เปลี่ยนไฟล์")
        self._change_btn.setObjectName("SecondaryBtn")
        self._change_btn.setCursor(Qt.PointingHandCursor)
        self._change_btn.clicked.connect(self.browse_requested.emit)

        l_lay.addWidget(self._loaded_icon, 0, Qt.AlignVCenter)
        l_lay.addLayout(l_info, 1)
        l_lay.addWidget(self._change_btn, 0, Qt.AlignVCenter)

        self._loaded_box.setVisible(False)
        self._root_lay.addWidget(self._empty_box)
        self._root_lay.addWidget(self._loaded_box)

    def apply_theme(self, theme: ThemePalette) -> None:
        self._theme = theme
        self._empty_icon.setPixmap(make_vector_pixmap("upload_file", theme.fg_secondary, 26))
        self._loaded_icon.setPixmap(make_vector_pixmap("file_ready", theme.ok, 24))

    def set_file(self, path: str, size_text: str) -> None:
        self._path = path
        has_file = bool(path)
        self.setProperty("hasFile", "true" if has_file else "false")
        self._empty_box.setVisible(not has_file)
        self._loaded_box.setVisible(has_file)
        if has_file:
            self._name_lbl.setText(os.path.basename(path))
            self._size_badge.setText(size_text)
            parent_dir = os.path.dirname(path)
            if len(parent_dir) > 54:
                parent_dir = "…" + parent_dir[-52:]
            self._path_lbl.setText(parent_dir)
            self._path_lbl.setToolTip(path)
        self.style().unpolish(self)
        self.style().polish(self)

    def set_interactive(self, enabled: bool) -> None:
        self._enabled = enabled
        self._change_btn.setEnabled(enabled)
        self.setCursor(Qt.PointingHandCursor if enabled else Qt.ArrowCursor)

    def mouseReleaseEvent(self, event: QMouseEvent) -> None:
        if self._enabled and event.button() == Qt.LeftButton and not self._path:
            self.browse_requested.emit()
        super().mouseReleaseEvent(event)

    def dragEnterEvent(self, event: QDragEnterEvent) -> None:
        if self._enabled and event.mimeData().hasUrls():
            for url in event.mimeData().urls():
                if url.toLocalFile().lower().endswith(".pst"):
                    self.setProperty("dragOver", "true")
                    self.style().unpolish(self)
                    self.style().polish(self)
                    event.acceptProposedAction()
                    return

    def dragLeaveEvent(self, _event) -> None:
        self.setProperty("dragOver", "false")
        self.style().unpolish(self)
        self.style().polish(self)

    def dropEvent(self, event: QDropEvent) -> None:
        self.setProperty("dragOver", "false")
        self.style().unpolish(self)
        self.style().polish(self)
        if not self._enabled:
            return
        for url in event.mimeData().urls():
            p = url.toLocalFile()
            if p.lower().endswith(".pst"):
                self.file_dropped.emit(p)
                break


class PartRowWidget(QFrame):
    """Single flat hairline row showing a finished `.zip` part."""

    def __init__(self, filename: str, entries: int, zip_size_text: str, theme: ThemePalette, parent=None) -> None:
        super().__init__(parent)
        self.setObjectName("PartRow")
        lay = QHBoxLayout(self)
        lay.setContentsMargins(0, 7, 4, 7)
        lay.setSpacing(8)

        self._icon = QLabel()
        self._icon.setFixedSize(14, 14)
        self._icon.setPixmap(make_vector_pixmap("check", theme.ok, 14))

        self._name = QLabel(filename)
        self._name.setFont(make_mono_font(9, 63))

        self._meta = QLabel(f"{entries:,} ไฟล์  ·  {zip_size_text}")
        self._meta.setObjectName("MonoMuted")

        lay.addWidget(self._icon)
        lay.addWidget(self._name, 1)
        lay.addWidget(self._meta)

    def apply_theme(self, theme: ThemePalette) -> None:
        self._icon.setPixmap(make_vector_pixmap("check", theme.ok, 14))
