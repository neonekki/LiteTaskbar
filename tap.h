// Shared IPC contract between LiteTaskbar.exe and LiteTaskbarTap.dll.
#pragma once
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>

#define TRAY_CLASS           L"Shell_TrayWnd"
#define SECONDARY_TRAY_CLASS L"Shell_SecondaryTrayWnd"

// Hidden message windows inside explorer.exe and ShellExperienceHost.exe.
#define TAP_WINDOW_CLASS       L"LiteTaskbar.Tap"
#define SHELL_TAP_WINDOW_CLASS L"LiteTaskbar.ShellTap"
#define TAP_READY_EVENT        L"Local\\LiteTaskbar.Ready"
#define LOG_FILE               L"LiteTaskbar.log"

enum TapMessage {
    TAP_APPLY  = WM_APP + 1,   // re-read registry settings and re-apply
    TAP_UNLOAD = WM_APP + 2,   // restore Windows' look and unload the DLL
};

// Sent via WM_NULL while WH_CALLWNDPROC is installed to start the TAP on the UI thread.
constexpr WPARAM TAP_PING = 0x4C544231;   // 'LTB1'

// Appends one UTF-8 line to %TEMP%\LiteTaskbar.log (truncates above 256 KB).
inline void LogLine(const wchar_t* fmt, ...)
{
    wchar_t path[MAX_PATH + 32], line[600];
    va_list a;
    va_start(a, fmt);
    _vsnwprintf_s(line, _TRUNCATE, fmt, a);
    va_end(a);

    const DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n > MAX_PATH) return;
    wcscat_s(path, LOG_FILE);

    HANDLE f = CreateFileW(path, GENERIC_READ | FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER sz{};
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 256 * 1024) {
        CloseHandle(f);
        f = CreateFileW(path, FILE_APPEND_DATA,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
    }

    char out[1300];
    const int len = WideCharToMultiByte(CP_UTF8, 0, line, -1, out, sizeof out - 2, nullptr, nullptr);
    if (len > 0) {
        out[len - 1] = '\r';
        out[len] = '\n';
        DWORD w = 0;
        WriteFile(f, out, (DWORD)(len + 1), &w, nullptr);
    }
    CloseHandle(f);
}
