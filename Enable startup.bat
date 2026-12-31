@echo off
REM Double-click this to make LiteTaskbar apply itself at every login.
setlocal
cd /d "%~dp0"

if not exist "%~dp0LiteTaskbar.exe" (
    echo LiteTaskbar.exe is not in this folder.
    echo Keep this file next to LiteTaskbar.exe and LiteTaskbarTap.dll.
    echo.
    pause
    exit /b 1
)

"%~dp0LiteTaskbar.exe" --install
if errorlevel 1 (
    echo.
    echo Could not enable startup - see %TEMP%\LiteTaskbar.log
    echo.
    pause
    exit /b 1
)

echo.
echo Enabled. LiteTaskbar starts with Windows and applies your chosen look
echo (lite mode applies once and exits with zero background processes;
echo full mode keeps one minimal tray icon).
echo.
echo Use "Disable startup.bat" in this folder to undo.
echo.
pause
