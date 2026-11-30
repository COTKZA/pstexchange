@echo off
setlocal
echo ============================================================
echo   PSTStream Desktop App - Full Windows Build
echo   (Native C/C++ Engine + PyQt5 Portable App)
echo ============================================================
echo.

REM 1. Ensure native engine bin\pststream.exe exists
if not exist "bin\pststream.exe" (
    echo [1/3] Building native C/C++ engine bin\pststream.exe...
    call build_engine.bat
    if %errorlevel% neq 0 (
        echo [ERROR] Engine build failed.
        exit /b 1
    )
) else (
    echo [1/3] Found existing bin\pststream.exe (run build_engine.bat to rebuild).
)

REM 2. Verify Python & dependencies
echo [2/3] Checking Python dependencies...
python --version >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] Python not found in PATH.
    exit /b 1
)

python -c "import PyQt5" >nul 2>&1
if %errorlevel% neq 0 (
    echo Installing PyQt5...
    python -m pip install -r desktop\requirements-desktop.txt
)

python -c "import PyInstaller" >nul 2>&1
if %errorlevel% neq 0 (
    echo Installing PyInstaller...
    python -m pip install pyinstaller
)

REM 3. Package portable Desktop App (--onedir for instant <0.5s startup)
echo [3/3] Packaging dist\PST2EML\PST2EML.exe...
python -m PyInstaller --noconfirm --clean PST2EML.spec
if %errorlevel% neq 0 (
    echo [ERROR] PyInstaller build failed.
    exit /b 1
)

echo.
echo ============================================================
echo   Build complete!
echo   Output folder: dist\PST2EML\
echo   Run:           dist\PST2EML\PST2EML.exe
echo   (No Docker or Outlook required on target machines)
echo ============================================================
endlocal
