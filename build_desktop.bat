@echo off
setlocal
cd /d "%~dp0"

set "FORCE_ENGINE=0"
if /i "%~1"=="--rebuild-engine" set "FORCE_ENGINE=1"

echo ============================================================
echo   PSTStream Desktop App - Portable Windows Build
echo   (Native C/C++ Engine + PyQt5 Portable App)
echo ============================================================
echo.

REM 1. Ensure native engine bin\pststream.exe exists (or force rebuild)
if "%FORCE_ENGINE%"=="1" (
    echo [1/3] Rebuilding native C/C++ engine bin\pststream.exe...
    call build_engine.bat
    if errorlevel 1 (
        echo [ERROR] Engine build failed.
        exit /b 1
    )
) else if not exist "bin\pststream.exe" (
    echo [1/3] bin\pststream.exe not found -- building native engine...
    call build_engine.bat
    if errorlevel 1 (
        echo [ERROR] Engine build failed.
        exit /b 1
    )
) else (
    echo [1/3] Using existing bin\pststream.exe.
)

REM 2. Verify Python & dependencies
echo [2/3] Checking Python dependencies...
python --version >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Python not found in PATH.
    exit /b 1
)

python -c "import PyQt5" >nul 2>&1
if errorlevel 1 (
    echo Installing PyQt5 from desktop\requirements-desktop.txt...
    python -m pip install -r desktop\requirements-desktop.txt
    if errorlevel 1 (
        echo [ERROR] Failed to install PyQt5.
        exit /b 1
    )
)

python -c "import PyInstaller" >nul 2>&1
if errorlevel 1 (
    echo Installing PyInstaller...
    python -m pip install pyinstaller
    if errorlevel 1 (
        echo [ERROR] Failed to install PyInstaller.
        exit /b 1
    )
)

REM 3. Package portable Desktop App (--onedir for instant <0.5s startup)
echo [3/3] Packaging dist\PST2EML\PST2EML.exe...
if exist "build\PST2EML" rmdir /s /q "build\PST2EML"
if not exist "build\PST2EML" mkdir "build\PST2EML"
python -m PyInstaller --noconfirm --clean PST2EML.spec
if errorlevel 1 (
    echo [ERROR] PyInstaller build failed.
    exit /b 1
)

if not exist "dist\PST2EML\PST2EML.exe" (
    echo [ERROR] Expected output missing: dist\PST2EML\PST2EML.exe
    exit /b 1
)
if not exist "dist\PST2EML\_internal\pststream.exe" (
    echo [ERROR] Bundled engine missing: dist\PST2EML\_internal\pststream.exe
    exit /b 1
)

echo.
echo ============================================================
echo   Desktop App build complete!
echo   Output folder: dist\PST2EML\
echo   Executable:    dist\PST2EML\PST2EML.exe
echo ============================================================
exit /b 0
