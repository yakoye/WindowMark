@echo off
rem Package the portable EXE built by build.bat in build/current.
rem Override using WINDOWMARK_BUILD_DIR or -BuildDir.
rem No arguments: dist/test. Use -Release for dist/vVERSION and both archives.
rem ASCII only for cmd.exe.

setlocal
cd /d "%~dp0"
chcp 65001 >nul

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0make-package.ps1" %*
set EXITCODE=%ERRORLEVEL%

echo.
if %EXITCODE% NEQ 0 (
    echo [FAILED] exit code %EXITCODE%
) else (
    echo [DONE]
)
echo.
echo Press any key to close...
pause >nul
exit /b %EXITCODE%
