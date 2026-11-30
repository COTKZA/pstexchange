# PSTStream Architecture (Windows Desktop App)

## Overview

`pstexchange` is a high-speed **Windows Desktop App** (`dist\PST2EML\PST2EML.exe`) powered by a standalone **Native C/C++ Multi-Core Streaming Engine (`bin\pststream.exe`)**:
- **Zero Outlook or Docker required** on target Windows machines.
- **Zero intermediate `.eml` temp files** on disk (streams PST → RAM EML → SIMD `libdeflate` → Split ZIP64 directly).
- **OpenCode-inspired PyQt5 UI** (`desktop/`) with bundled `IBM Plex Mono` & `IBM Plex Sans Thai` fonts and Dark Espresso / Light Paper themes.

## High-Speed Streaming Pipeline

```text
Input .pst (Read-Only, OS Page Cache)
  │
  ├──► Coordinator Process
  │      • Reads lightweight Descriptor Tree only (< 1–2s even on 50 GB PST)
  │      • Assigns deterministic collision-free folder/item paths
  │      • Dispatches round-robin shards (balances huge Inbox across all cores)
  │
  ├──► Worker Process 1..N (Isolated memory: zero libpst thread-safety bugs)
  │      • libpst pst_parse_item() with debug malloc overhead disabled
  │      • Renders EML/vCard/iCal directly into reusable RAM buffer (MemBuf)
  │      • Fast 57-byte-block Base64 encoder (zero per-byte branching)
  │      • SIMD libdeflate (AVX2/AVX-512) raw DEFLATE + CRC-32
  │      • Auto-fallback to STORE (method 0) if compressed >= raw
  │      • Streams compact binary frames over 1 MB pipes
  │
  └──► Coordinator ZIP64 Split Writer
         • 8 MB sequential write buffer (zero per-entry fseek/ftell flushes)
         • Exact compressed size known before header write -> exact max part size
         • Full ZIP64 (> 4 GiB parts, > 65,535 entries, UTF-8 Thai filenames)
         • Atomic rename *.zip.partial -> *.zip
         • Emits throttled (250 ms) JSON-lines telemetry (MB/s, ETA, Part, Items)
```

## Build & Run Commands

- **Run Desktop App (Portable `.exe`):**
  ```bat
  dist\PST2EML\PST2EML.exe
  ```
- **Run from Python source:**
  ```bat
  python pst2eml.py
  ```
- **Rebuild static Windows x64 Engine (`bin\pststream.exe`, uses Docker MinGW builder on dev machine):**
  ```bat
  build_engine.bat
  ```
- **Rebuild Portable Windows Desktop App (`dist\PST2EML\`):**
  ```bat
  build_desktop.bat
  ```
- **Run Verification Tests:**
  ```bat
  python tests\verify_pststream.py
  python tests\verify_pststream.py --pst path\to\mailbox.pst
  ```
