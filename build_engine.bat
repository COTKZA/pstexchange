@echo off
setlocal
cd /d "%~dp0"

set "LIBDEFLATE_REPO=https://github.com/ebiggers/libdeflate.git"
set "LIBDEFLATE_REV=ff712ddfbc808567b518ec6aba19d49e54006c0b"
set "LIBPST_REPO=https://github.com/pst-format/libpst.git"
set "LIBPST_REV=cc600ee98c4ed23b8ab0bc2cf6b6c6e9cb587e89"

echo ============================================================
echo   Building Native Windows Engine: bin\pststream.exe
echo   (Cross-compiled static x64 via Docker MinGW-w64)
echo ============================================================
echo.

REM 1. Ensure third_party sources exist (handles fresh git clone without submodules)
call :ensure_dep "engine\third_party\libdeflate" "engine\third_party\libdeflate\CMakeLists.txt" "%LIBDEFLATE_REPO%" "%LIBDEFLATE_REV%" "libdeflate"
if errorlevel 1 exit /b 1

call :ensure_dep "engine\third_party\libpst" "engine\third_party\libpst\src\libpst.c" "%LIBPST_REPO%" "%LIBPST_REV%" "libpst"
if errorlevel 1 exit /b 1

REM 2. Check Docker CLI and running Docker Engine
where docker >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Docker CLI not found in PATH. Please install Docker Desktop.
    exit /b 1
)

docker info >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Docker Engine is not running.
    echo         Please open Docker Desktop, wait until Engine is Running, then retry.
    exit /b 1
)

if not exist "bin" mkdir "bin"

REM 3. Cross-compile static Windows x64 pststream.exe via Docker BuildKit
docker build --target export --output type=local,dest=bin -f engine/Dockerfile.win-builder .
if errorlevel 1 (
    echo [ERROR] Failed to build bin\pststream.exe
    exit /b 1
)

if not exist "bin\pststream.exe" (
    echo [ERROR] Build finished but bin\pststream.exe was not created.
    exit /b 1
)

echo.
echo [OK] Built successfully: bin\pststream.exe
bin\pststream.exe --version
if errorlevel 1 (
    echo [ERROR] bin\pststream.exe failed version check.
    exit /b 1
)
exit /b 0

:ensure_dep
set "DEP_DIR=%~1"
set "DEP_MARKER=%~2"
set "DEP_REPO=%~3"
set "DEP_REV=%~4"
set "DEP_NAME=%~5"

if exist "%DEP_MARKER%" (
    echo [deps] %DEP_NAME% ready.
    exit /b 0
)

echo [deps] %DEP_NAME% missing -- fetching from %DEP_REPO%...
where git >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Git is required to download missing dependency: %DEP_NAME%
    exit /b 1
)

if exist "%DEP_DIR%" rmdir /s /q "%DEP_DIR%"
git clone "%DEP_REPO%" "%DEP_DIR%"
if errorlevel 1 (
    echo [ERROR] Failed to clone %DEP_NAME% from %DEP_REPO%
    exit /b 1
)

git -C "%DEP_DIR%" checkout "%DEP_REV%"
if errorlevel 1 (
    echo [ERROR] Failed to checkout %DEP_NAME% commit %DEP_REV%
    exit /b 1
)

if not exist "%DEP_MARKER%" (
    echo [ERROR] Expected file missing after checkout: %DEP_MARKER%
    exit /b 1
)
echo [deps] %DEP_NAME% checked out at %DEP_REV%.
exit /b 0
