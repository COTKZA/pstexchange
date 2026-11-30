"""Entrypoint for the PSTStream Desktop Application.

Replaces the legacy PowerShell + Outlook COM implementation with the modern
PyQt5 GUI backed by the native multi-core C/C++ `pststream.exe` engine.
"""

from desktop.main import main

if __name__ == "__main__":
    main()
