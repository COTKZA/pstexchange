# Design System (`DESIGN.md`) — PSTStream Desktop App

## Visual Direction
- **Mode:** `Operate` (precision desktop utility — high scanability, zero decorative clutter, immediate task execution).
- **Aesthetic Reference:** OpenCode (`https://opencode.ai/th`) — warm monochrome ink, architectural 1px hairline grid, sharp `4px` corners, high-contrast inverted active states, and paired monospace + Thai geometric sans typography.
- **Themes:** Supports both **Dark Espresso** (default) and **Light Paper** via 1-click top-bar toggle.

## Color Tokens

| Role | Dark Espresso (`dark`) | Light Paper (`light`) | Usage |
|---|---|---|---|
| `bg` | `#131010` | `#fdfcfc` | Primary workspace canvas |
| `bg_rail` | `#181414` | `#f5f3f2` | Top bar & right telemetry rail |
| `bg_surface` | `#1d1919` | `#ffffff` | Inputs, drop zone, segmented track |
| `bg_hover` | `#252020` | `#efecea` | Interactive hover fill |
| `bg_active` | `#2e2828` | `#e5e1df` | Pressed state & size badges |
| `border` | `#2e2929` | `#e4dfdd` | 1px flat architectural hairlines |
| `border_strong` | `#4a4242` | `#c6bfbc` | Control borders & hover outline |
| `border_focus` | `#9a9090` | `#5e5757` | Keyboard focus outline |
| `fg` | `#fdfcfc` | `#1c1919` | Primary text & inverted CTA bg |
| `fg_secondary` | `#b5adad` | `#595252` | Field labels & inactive buttons |
| `fg_muted` | `#8e8585` | `#736b6b` | Helper copy, paths, muted metadata (≥ 4.5:1 AA) |
| `cta_bg` / `cta_fg` | `#fdfcfc` / `#131010` | `#1c1919` / `#fdfcfc` | Primary action & active segmented tab |
| `ok` | `#3fb950` | `#1f883d` | Ready indicator, completed parts, 100% state |
| `warn` | `#d99b43` | `#b06d14` | Indexing state |
| `err` | `#e5534b` | `#cf222e` | Cancel action & error messages |

## Typography (Bundled OFL TTFs in `desktop/fonts/`)
- **Monospace (`IBM Plex Mono`, fallback `Cascadia Mono`):** Split-weight wordmark (`pst` Medium muted + `stream` Bold primary), paths, sizes, speeds (`MB/s`), percentages, timers, and `.zip` filenames.
- **Thai UI (`IBM Plex Sans Thai`, fallback `Leelawadee UI` / `Segoe UI`):** All Thai labels, presets, status messages, helper copy, and buttons.

## Layout & Component Grammar
- **Zero nested rounded cards:** Screen is divided by flat 1px `HairlineH` / `HairlineV` frames into a 52px top command bar and an asymmetric 54% / 46% 2-column workspace (Setup left, Live Telemetry & Output Stream right).
- **Custom Vector Icons (`desktop/theme.py`):** 1.5px stroke `QPainter` icons (zero emoji glyphs).
- **Custom Controls (`desktop/widgets.py`):** `PstDropZone` (empty <-> loaded transform), `SegmentedControl` (OpenCode horizontal tab selector for compression presets & GB/MB unit), `WorkerStepper` (`−` / value / `+`), `PrecisionProgressBar` (6px rail with indeterminate indexing scan), `OpenCodeCheckBox` (custom vector checkmark), `ElidedLabel` (middle ellipsis for long paths).
