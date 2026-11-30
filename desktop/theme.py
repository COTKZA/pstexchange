"""OpenCode.ai/th inspired design system tokens, font loader, QSS, and vector icons.

Provides two authentic OpenCode themes:
- `dark`:  Warm espresso-charcoal (#131010 ground, #fdfcfc warm ink, 1px #2e2929 hairlines)
- `light`: Warm editorial paper (#fdfcfc ground, #1c1919 warm ink, 1px #e4dfdd hairlines)
"""

from __future__ import annotations

import os
import sys
from dataclasses import dataclass

from PyQt5.QtCore import QPointF, QRectF, Qt
from PyQt5.QtGui import QColor, QFont, QFontDatabase, QIcon, QPainter, QPainterPath, QPen, QPixmap


@dataclass(frozen=True)
class ThemePalette:
    name: str
    bg: str
    bg_rail: str
    bg_surface: str
    bg_hover: str
    bg_active: str
    border: str
    border_strong: str
    border_focus: str
    fg: str
    fg_secondary: str
    fg_muted: str
    cta_bg: str
    cta_fg: str
    cta_hover: str
    cta_disabled_bg: str
    cta_disabled_fg: str
    seg_active_bg: str
    seg_active_fg: str
    ok: str
    ok_bg: str
    warn: str
    err: str
    err_bg: str
    track: str
    bar_fill: str


DARK_THEME = ThemePalette(
    name="dark",
    bg="#131010",
    bg_rail="#181414",
    bg_surface="#1d1919",
    bg_hover="#252020",
    bg_active="#2e2828",
    border="#2e2929",
    border_strong="#4a4242",
    border_focus="#9a9090",
    fg="#fdfcfc",
    fg_secondary="#b5adad",
    fg_muted="#8e8585",
    cta_bg="#fdfcfc",
    cta_fg="#131010",
    cta_hover="#e7e3e3",
    cta_disabled_bg="#262121",
    cta_disabled_fg="#6e6666",
    seg_active_bg="#fdfcfc",
    seg_active_fg="#131010",
    ok="#3fb950",
    ok_bg="#18271c",
    warn="#d99b43",
    err="#e5534b",
    err_bg="#2b1818",
    track="#292424",
    bar_fill="#fdfcfc",
)

LIGHT_THEME = ThemePalette(
    name="light",
    bg="#fdfcfc",
    bg_rail="#f5f3f2",
    bg_surface="#ffffff",
    bg_hover="#efecea",
    bg_active="#e5e1df",
    border="#e4dfdd",
    border_strong="#c6bfbc",
    border_focus="#5e5757",
    fg="#1c1919",
    fg_secondary="#595252",
    fg_muted="#736b6b",
    cta_bg="#1c1919",
    cta_fg="#fdfcfc",
    cta_hover="#332e2e",
    cta_disabled_bg="#e8e4e2",
    cta_disabled_fg="#968e8e",
    seg_active_bg="#1c1919",
    seg_active_fg="#fdfcfc",
    ok="#1f883d",
    ok_bg="#eaf6ee",
    warn="#b06d14",
    err="#cf222e",
    err_bg="#fbeceb",
    track="#e5e1df",
    bar_fill="#1c1919",
)


# ---------------------------------------------------------------------------
# Bundled IBM Plex Mono + IBM Plex Sans Thai font loader
# ---------------------------------------------------------------------------
_FONTS_LOADED = False
FONT_UI = "Segoe UI"
FONT_MONO = "Cascadia Mono"


def _fonts_dir() -> str:
    candidates = []
    if getattr(sys, "frozen", False):
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            candidates.append(os.path.join(meipass, "desktop", "fonts"))
        candidates.append(os.path.join(os.path.dirname(sys.executable), "desktop", "fonts"))
    candidates.append(os.path.join(os.path.dirname(__file__), "fonts"))
    for p in candidates:
        if os.path.isdir(p):
            return p
    return ""


def load_bundled_fonts() -> tuple[str, str]:
    """Load bundled IBM Plex Sans Thai & IBM Plex Mono TTFs once."""
    global _FONTS_LOADED, FONT_UI, FONT_MONO
    if _FONTS_LOADED:
        return FONT_UI, FONT_MONO
    _FONTS_LOADED = True

    fdir = _fonts_dir()
    loaded_families: set[str] = set()
    if fdir:
        for fname in sorted(os.listdir(fdir)):
            if fname.lower().endswith(".ttf"):
                fpath = os.path.join(fdir, fname)
                try:
                    with open(fpath, "rb") as ff:
                        fid = QFontDatabase.addApplicationFontFromData(ff.read())
                except OSError:
                    fid = -1
                if fid != -1:
                    loaded_families.update(QFontDatabase.applicationFontFamilies(fid))

    all_fams = set(QFontDatabase().families()) | loaded_families

    for cand in ("IBM Plex Sans Thai", "Leelawadee UI", "Segoe UI", "Tahoma"):
        if cand in all_fams:
            FONT_UI = cand
            break

    for cand in ("IBM Plex Mono", "Cascadia Mono", "Consolas", "Courier New"):
        if cand in all_fams:
            FONT_MONO = cand
            break

    return FONT_UI, FONT_MONO


def make_ui_font(pt: int = 10, weight: int = QFont.Normal) -> QFont:
    f = QFont(FONT_UI, pt)
    f.setWeight(weight)
    return f


def make_mono_font(pt: int = 10, weight: int = QFont.Normal) -> QFont:
    f = QFont(FONT_MONO, pt)
    f.setWeight(weight)
    f.setStyleHint(QFont.Monospace)
    return f


# ---------------------------------------------------------------------------
# Minimalist crisp QPainter vector icons (1.5px stroke, zero emoji)
# ---------------------------------------------------------------------------
def make_vector_icon(kind: str, color_hex: str, size: int = 16) -> QIcon:
    pm = make_vector_pixmap(kind, color_hex, size)
    return QIcon(pm)


def make_vector_pixmap(kind: str, color_hex: str, size: int = 16, dpr: float = 2.0) -> QPixmap:
    px_size = int(size * dpr)
    pm = QPixmap(px_size, px_size)
    pm.setDevicePixelRatio(dpr)
    pm.fill(Qt.transparent)

    p = QPainter(pm)
    p.setRenderHint(QPainter.Antialiasing, True)
    pen = QPen(QColor(color_hex), 1.5, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin)
    p.setPen(pen)
    p.setBrush(Qt.NoBrush)

    s = float(size)
    if kind == "sun":
        c = s / 2.0
        r = s * 0.21
        p.drawEllipse(QPointF(c, c), r, r)
        for dx, dy in (
            (0, -1), (0, 1), (-1, 0), (1, 0),
            (-0.71, -0.71), (0.71, -0.71), (-0.71, 0.71), (0.71, 0.71),
        ):
            p.drawLine(
                QPointF(c + dx * s * 0.32, c + dy * s * 0.32),
                QPointF(c + dx * s * 0.43, c + dy * s * 0.43),
            )
    elif kind == "moon":
        path = QPainterPath()
        path.moveTo(s * 0.62, s * 0.18)
        path.cubicTo(s * 0.32, s * 0.22, s * 0.20, s * 0.56, s * 0.38, s * 0.76)
        path.cubicTo(s * 0.54, s * 0.90, s * 0.78, s * 0.80, s * 0.84, s * 0.60)
        path.cubicTo(s * 0.62, s * 0.64, s * 0.48, s * 0.44, s * 0.62, s * 0.18)
        p.drawPath(path)
    elif kind == "folder":
        path = QPainterPath()
        path.moveTo(s * 0.14, s * 0.28)
        path.lineTo(s * 0.42, s * 0.28)
        path.lineTo(s * 0.50, s * 0.38)
        path.lineTo(s * 0.86, s * 0.38)
        path.lineTo(s * 0.86, s * 0.78)
        path.lineTo(s * 0.14, s * 0.78)
        path.closeSubpath()
        p.drawPath(path)
    elif kind == "upload_file":
        # Minimal document outline + upward/inward drop arrow
        path = QPainterPath()
        path.moveTo(s * 0.24, s * 0.14)
        path.lineTo(s * 0.60, s * 0.14)
        path.lineTo(s * 0.78, s * 0.32)
        path.lineTo(s * 0.78, s * 0.86)
        path.lineTo(s * 0.24, s * 0.86)
        path.closeSubpath()
        p.drawPath(path)
        p.drawLine(QPointF(s * 0.58, s * 0.14), QPointF(s * 0.58, s * 0.32))
        p.drawLine(QPointF(s * 0.58, s * 0.32), QPointF(s * 0.78, s * 0.32))
        # Down-into-archive arrow inside
        p.drawLine(QPointF(s * 0.51, s * 0.44), QPointF(s * 0.51, s * 0.70))
        p.drawLine(QPointF(s * 0.41, s * 0.60), QPointF(s * 0.51, s * 0.70))
        p.drawLine(QPointF(s * 0.61, s * 0.60), QPointF(s * 0.51, s * 0.70))
    elif kind == "file_ready":
        path = QPainterPath()
        path.moveTo(s * 0.22, s * 0.14)
        path.lineTo(s * 0.60, s * 0.14)
        path.lineTo(s * 0.78, s * 0.32)
        path.lineTo(s * 0.78, s * 0.86)
        path.lineTo(s * 0.22, s * 0.86)
        path.closeSubpath()
        p.drawPath(path)
        p.drawLine(QPointF(s * 0.36, s * 0.58), QPointF(s * 0.47, s * 0.69))
        p.drawLine(QPointF(s * 0.47, s * 0.69), QPointF(s * 0.66, s * 0.48))
    elif kind == "check":
        p.drawLine(QPointF(s * 0.20, s * 0.54), QPointF(s * 0.42, s * 0.75))
        p.drawLine(QPointF(s * 0.42, s * 0.75), QPointF(s * 0.82, s * 0.30))
    elif kind == "arrow_out":
        p.drawLine(QPointF(s * 0.30, s * 0.70), QPointF(s * 0.72, s * 0.28))
        p.drawLine(QPointF(s * 0.44, s * 0.28), QPointF(s * 0.72, s * 0.28))
        p.drawLine(QPointF(s * 0.72, s * 0.28), QPointF(s * 0.72, s * 0.56))
    elif kind == "minus":
        p.drawLine(QPointF(s * 0.26, s * 0.50), QPointF(s * 0.74, s * 0.50))
    elif kind == "plus":
        p.drawLine(QPointF(s * 0.26, s * 0.50), QPointF(s * 0.74, s * 0.50))
        p.drawLine(QPointF(s * 0.50, s * 0.26), QPointF(s * 0.50, s * 0.74))
    elif kind == "zip":
        p.drawRoundedRect(QRectF(s * 0.18, s * 0.18, s * 0.64, s * 0.64), 2.0, 2.0)
        p.drawLine(QPointF(s * 0.50, s * 0.24), QPointF(s * 0.50, s * 0.76))
        for y in (0.34, 0.48, 0.62):
            p.drawLine(QPointF(s * 0.42, s * y), QPointF(s * 0.58, s * y))

    p.end()
    return pm


# ---------------------------------------------------------------------------
# Stylesheet builder
# ---------------------------------------------------------------------------
def build_qss(t: ThemePalette) -> str:
    return f"""
QMainWindow, QWidget#MainRoot, QWidget#LeftPane {{
    background-color: {t.bg};
    color: {t.fg};
    font-family: "{FONT_UI}", "Segoe UI", sans-serif;
    font-size: 13px;
}}

QWidget {{
    color: {t.fg};
    font-family: "{FONT_UI}", "Segoe UI", sans-serif;
    font-size: 13px;
}}

QWidget#TransparentBox {{
    background: transparent;
}}

QWidget#TopBar, QWidget#RightRail {{
    background-color: {t.bg_rail};
}}

QMessageBox {{
    background-color: {t.bg};
    color: {t.fg};
}}

QFrame#HairlineH, QFrame#HairlineV {{
    background-color: {t.border};
    border: none;
}}

/* Labels */
QLabel {{
    background: transparent;
}}
QLabel#WordmarkMuted {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 16px;
    font-weight: 500;
    color: {t.fg_muted};
}}
QLabel#WordmarkStrong {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 16px;
    font-weight: 700;
    color: {t.fg};
}}
QLabel#VersionTag {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 11px;
    color: {t.fg_muted};
    background-color: {t.bg_surface};
    border: 1px solid {t.border};
    border-radius: 4px;
    padding: 3px 8px;
}}
QLabel#FieldLabel {{
    font-size: 12px;
    font-weight: 600;
    color: {t.fg_secondary};
}}
QLabel#HelperText {{
    font-size: 12px;
    color: {t.fg_muted};
}}
QLabel#MonoValue {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 13px;
    font-weight: 600;
    color: {t.fg};
}}
QLabel#MonoLarge {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 26px;
    font-weight: 700;
    color: {t.fg};
}}
QLabel#MonoMuted {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 11px;
    color: {t.fg_muted};
}}
QLabel#StatusText {{
    font-size: 13px;
    font-weight: 600;
    color: {t.fg};
}}
QLabel#StatusTextError {{
    font-size: 13px;
    font-weight: 600;
    color: {t.err};
}}
QLabel#StatusTextOk {{
    font-size: 13px;
    font-weight: 600;
    color: {t.ok};
}}
QLabel#SizeBadge {{
    font-family: "{FONT_MONO}", monospace;
    font-size: 11px;
    font-weight: 600;
    color: {t.fg};
    background-color: {t.bg_active};
    border: 1px solid {t.border_strong};
    border-radius: 4px;
    padding: 2px 7px;
}}

/* Drop Zone */
QFrame#DropZone {{
    background-color: {t.bg_surface};
    border: 1px dashed {t.border_strong};
    border-radius: 4px;
}}
QFrame#DropZone:hover {{
    background-color: {t.bg_hover};
    border: 1px dashed {t.border_focus};
}}
QFrame#DropZone[dragOver="true"] {{
    background-color: {t.bg_active};
    border: 1px solid {t.fg};
}}
QFrame#DropZone[hasFile="true"] {{
    background-color: {t.bg_surface};
    border: 1px solid {t.border};
}}
QFrame#DropZone[hasFile="true"]:hover {{
    border: 1px solid {t.border_strong};
}}

/* Inputs */
QLineEdit {{
    background-color: {t.bg_surface};
    color: {t.fg};
    border: 1px solid {t.border};
    border-radius: 4px;
    padding: 8px 10px;
    font-family: "{FONT_MONO}", "{FONT_UI}", monospace;
    font-size: 12px;
    selection-background-color: {t.fg};
    selection-color: {t.bg};
}}
QLineEdit:hover {{
    border-color: {t.border_strong};
}}
QLineEdit:focus {{
    border-color: {t.border_focus};
}}
QLineEdit:disabled {{
    color: {t.fg_muted};
    background-color: {t.bg_rail};
}}

/* Segmented Bar Container */
QFrame#SegmentedContainer {{
    background-color: {t.bg_surface};
    border: 1px solid {t.border};
    border-radius: 4px;
}}
QPushButton#SegItem {{
    background-color: transparent;
    border: none;
    border-radius: 3px;
    padding: 7px 10px;
    color: {t.fg_secondary};
    font-family: "{FONT_MONO}", "{FONT_UI}", monospace;
    font-size: 12px;
    font-weight: 500;
}}
QPushButton#SegItem:hover {{
    background-color: {t.bg_hover};
    color: {t.fg};
}}
QPushButton#SegItem[active="true"] {{
    background-color: {t.seg_active_bg};
    color: {t.seg_active_fg};
    font-weight: 700;
}}
QPushButton#SegItem:disabled {{
    color: {t.fg_muted};
}}

/* Stepper */
QFrame#StepperBox {{
    background-color: {t.bg_surface};
    border: 1px solid {t.border};
    border-radius: 4px;
}}
QPushButton#StepperBtn {{
    background: transparent;
    border: none;
    border-radius: 3px;
    padding: 0px;
    color: {t.fg_secondary};
}}
QPushButton#StepperBtn:hover {{
    background-color: {t.bg_hover};
    color: {t.fg};
}}
QPushButton#StepperBtn:disabled {{
    color: {t.fg_muted};
}}

/* Buttons */
QPushButton#PrimaryCta {{
    background-color: {t.cta_bg};
    color: {t.cta_fg};
    border: 1px solid {t.cta_bg};
    border-radius: 4px;
    padding: 11px 18px;
    font-size: 13px;
    font-weight: 700;
}}
QPushButton#PrimaryCta:hover {{
    background-color: {t.cta_hover};
    border-color: {t.cta_hover};
}}
QPushButton#PrimaryCta:disabled {{
    background-color: {t.cta_disabled_bg};
    color: {t.cta_disabled_fg};
    border-color: {t.border};
}}

QPushButton#SecondaryBtn {{
    background-color: {t.bg_surface};
    color: {t.fg};
    border: 1px solid {t.border};
    border-radius: 4px;
    padding: 7px 12px;
    font-size: 12px;
    font-weight: 600;
}}
QPushButton#SecondaryBtn:hover {{
    background-color: {t.bg_hover};
    border-color: {t.border_strong};
}}
QPushButton#SecondaryBtn:disabled {{
    color: {t.fg_muted};
    background-color: {t.bg_rail};
}}

QPushButton#GhostBtn {{
    background-color: transparent;
    color: {t.fg_secondary};
    border: 1px solid transparent;
    border-radius: 4px;
    padding: 5px 9px;
    font-size: 12px;
    font-weight: 500;
}}
QPushButton#GhostBtn:hover {{
    background-color: {t.bg_hover};
    border-color: {t.border};
    color: {t.fg};
}}

QPushButton#DangerBtn {{
    background-color: transparent;
    color: {t.err};
    border: 1px solid {t.err};
    border-radius: 4px;
    padding: 11px 16px;
    font-size: 13px;
    font-weight: 600;
}}
QPushButton#DangerBtn:hover {{
    background-color: {t.err_bg};
}}
QPushButton#DangerBtn:disabled {{
    color: {t.fg_muted};
    border-color: {t.border};
}}

QPushButton#OpenOutBtn {{
    background-color: {t.bg_surface};
    color: {t.fg};
    border: 1px solid {t.border_strong};
    border-radius: 4px;
    padding: 8px 14px;
    font-size: 12px;
    font-weight: 600;
}}
QPushButton#OpenOutBtn:hover {{
    background-color: {t.bg_hover};
    border-color: {t.fg};
}}

/* Checkboxes */
QCheckBox {{
    background: transparent;
    color: {t.fg_secondary};
    font-size: 12px;
    spacing: 7px;
}}
QCheckBox:hover {{
    color: {t.fg};
}}
QCheckBox::indicator {{
    width: 14px;
    height: 14px;
    border-radius: 3px;
    border: 1px solid {t.border_strong};
    background-color: {t.bg_surface};
}}
QCheckBox::indicator:hover {{
    border-color: {t.fg};
}}
QCheckBox::indicator:checked {{
    background-color: {t.fg};
    border-color: {t.fg};
}}
QCheckBox:disabled {{
    color: {t.fg_muted};
}}

/* Scroll Area & Minimal Scrollbar */
QScrollArea {{
    background: transparent;
    border: none;
}}
QScrollArea > QWidget > QWidget {{
    background: transparent;
}}
QScrollBar:vertical {{
    background: transparent;
    width: 6px;
    margin: 2px 0;
}}
QScrollBar::handle:vertical {{
    background: {t.border_strong};
    border-radius: 3px;
    min-height: 24px;
}}
QScrollBar::handle:vertical:hover {{
    background: {t.fg_muted};
}}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {{
    height: 0px;
    background: none;
}}

/* Telemetry Grid Cells (flat hairline dividers, not nested cards) */
QWidget#TelemetryCell {{
    background: transparent;
}}
QFrame#PartRow {{
    background: transparent;
    border-bottom: 1px solid {t.border};
}}
"""
