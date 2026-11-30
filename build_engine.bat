@echo off
setlocal
echo ============================================================
echo   Building Native Windows Engine: bin\pststream.exe
echo   (Cross-compiled static x64 via Docker MinGW-w64)
echo ============================================================
echo.

where docker >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] Docker is required to cross-compile pststream.exe.
    exit /b 1
)

if not exist "bin" mkdir bin

docker build --target export --output type=local,dest=bin -f engine/Dockerfile.win-builder .
if %errorlevel% neq 0 (
    echo [ERROR] Failed to build pststream.exe
    exit /b 1
)

echo.
echo [OK] Built successfully: bin\pststream.exe
bin\pststream.exe --version
endlocal
