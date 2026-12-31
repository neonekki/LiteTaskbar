@echo off
REM Double-click this to stop LiteTaskbar from starting with Windows and restore the default taskbar.
setlocal
cd /d "%~dp0"

if not exist "%~dp0LiteTaskbar.exe" (
    echo LiteTaskbar.exe is not in this folder.
    echo Keep this file next to LiteTaskbar.exe and LiteTaskbarTap.dll.
    echo.
    pause
    exit /b 1
)

"%~dp0LiteTaskbar.exe" --uninstall
if errorlevel 1 (
    echo.
    echo Could not remove the startup entry - see %TEMP%\LiteTaskbar.log
    echo.
    pause
    exit /b 1
)

echo.
echo LiteTaskbar will no longer start with Windows, any tray app is stopped,
echo and Windows' default taskbar look has been restored.
echo.
pause
