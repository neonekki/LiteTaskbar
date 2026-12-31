// LiteTaskbar.exe: applies the chosen taskbar look and either exits immediately (lite mode)
// or stays in the notification area with minimal RAM/0% CPU to restore after Explorer restarts
// (full mode).
//
//   LiteTaskbar.exe                          open the WinUI 3 setup window (or built-in fallback)
//   LiteTaskbar.exe --apply                  apply the saved look without opening setup
//   LiteTaskbar.exe --off                    restore Windows' default look and unload the TAP
//   LiteTaskbar.exe --setup                  show the setup window
//   LiteTaskbar.exe --mode lite|full         choose run mode (default: lite)
//   LiteTaskbar.exe --background             run the minimal full-mode tray app
//   LiteTaskbar.exe --stop-background        stop the tray app
//   LiteTaskbar.exe --shape windows|floating|islands
//   LiteTaskbar.exe --material windows|clear|acrylic|tinted|solid
//   LiteTaskbar.exe --tint accent|RRGGBB     tint colour for tinted material
//   LiteTaskbar.exe --tint-strength <0-100>  tint strength percent
//   LiteTaskbar.exe --taskbar clear|RRGGBB   shortcut for clear or solid colour
//   LiteTaskbar.exe --opacity <0-100>        solid colour opacity
//   LiteTaskbar.exe --separator on|off       keep (on) or remove (off) top separator line
//   LiteTaskbar.exe --indicator windows|wide|dot
//   LiteTaskbar.exe --time-only on|off       hide date in taskbar clock
//   LiteTaskbar.exe --semibold-clock on|off  semibold clock text
//   LiteTaskbar.exe --preview clear|default|RRGGBB
//   LiteTaskbar.exe --preview-opacity <0-100>
//   LiteTaskbar.exe --menu default|RRGGBB    right-click menus (taskbar, Win+X, app jump lists)
//   LiteTaskbar.exe --menu-opacity <0-100>
//   LiteTaskbar.exe --install                apply, enable startup, confirm
//   LiteTaskbar.exe --uninstall              stop tray app, remove startup, restore look
//   LiteTaskbar.exe --startup                login entry for lite mode

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <uxtheme.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "resource.h"
#include "settings.h"
#include "tap.h"

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
                        "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' " \
                        "language='*'\"")

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

static constexpr DWORD kColorNone    = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
static constexpr DWORD kColorDefault = 0xFFFFFFFF;   // DWMWA_COLOR_DEFAULT
static constexpr const wchar_t* kDllName = L"LiteTaskbarTap.dll";

// Full-mode resident tray app
static constexpr const wchar_t* kBackgroundClass = L"LiteTaskbar.Background";
static constexpr const wchar_t* kBackgroundMutex = L"Local\\LiteTaskbar.Background";
static constexpr UINT kTrayCallback = WM_APP + 1;
static constexpr UINT kTrayReload   = WM_APP + 2;
static constexpr UINT_PTR kRetryTimer = 1;
static constexpr UINT_PTR kTrayTimer  = 2;
static constexpr UINT kTrayId = 1;
static UINT g_taskbarCreated = 0;

struct ACCENT_POLICY { int State; int Flags; unsigned Color; int Anim; };
struct WCAD          { int Attr; void* Data; ULONG Size; };
typedef BOOL (WINAPI* PFN_SWCA)(HWND, WCAD*);

#define LOG(...) LogLine(__VA_ARGS__)

// --- CLI parsing -------------------------------------------------------------------------------

static bool HasArg(LPCWSTR cmd, const wchar_t* flag)
{
    if (!cmd) return false;
    const size_t n = wcslen(flag);
    for (const wchar_t* p = cmd; (p = wcsstr(p, flag)) != nullptr; p += n) {
        const wchar_t before = (p == cmd) ? L' ' : p[-1];
        const wchar_t after = p[n];
        if ((before == L' ' || before == L'\t' || before == L'"') &&
            (after == 0 || after == L' ' || after == L'\t' || after == L'='))
            return true;
    }
    return false;
}

static bool ValueAfter(LPCWSTR cmd, const wchar_t* flag, wchar_t* out, size_t cch)
{
    if (!cmd) return false;
    const size_t len = wcslen(flag);
    const wchar_t* p = cmd;
    for (; (p = wcsstr(p, flag)) != nullptr; p += len) {
        const wchar_t before = (p == cmd) ? L' ' : p[-1];
        const wchar_t after = p[len];
        if ((before == L' ' || before == L'\t' || before == L'"') &&
            (after == 0 || after == L' ' || after == L'\t' || after == L'='))
            break;
    }
    if (!p) return false;
    p += len;
    while (*p == L' ' || *p == L'\t' || *p == L'=') p++;

    size_t n = 0;
    if (*p == L'"') {
        for (++p; *p && *p != L'"' && n + 1 < cch; p++) out[n++] = *p;
    } else {
        while (*p && *p != L' ' && *p != L'\t' && n + 1 < cch) out[n++] = *p++;
    }
    out[n] = 0;
    return n > 0;
}

static bool ParseHex(const wchar_t* token, DWORD* rgb)
{
    const wchar_t* p = token[0] == L'#' ? token + 1 : token;
    if (wcslen(p) != 6) return false;
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end) return false;
    *rgb = (DWORD)(v & 0xFFFFFFul);
    return true;
}

static bool ParsePercent(const wchar_t* token, DWORD* out)
{
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(token, &end, 10);
    if (!end || *end || !token[0] || v > 100) return false;
    *out = (DWORD)v;
    return true;
}

static bool ParseOnOff(const wchar_t* token, bool* out)
{
    if (!_wcsicmp(token, L"on") || !_wcsicmp(token, L"true") || !_wcsicmp(token, L"1")) { *out = true; return true; }
    if (!_wcsicmp(token, L"off") || !_wcsicmp(token, L"false") || !_wcsicmp(token, L"0")) { *out = false; return true; }
    return false;
}

static int ParsePreviewArg(LPCWSTR cmd, DWORD* mode, DWORD* color)
{
    wchar_t token[32];
    if (!ValueAfter(cmd, L"--preview", token, _countof(token)) &&
        !ValueAfter(cmd, L"--preview-color", token, _countof(token)))
        return 0;

    if (!_wcsicmp(token, L"clear") || !_wcsicmp(token, L"none")) { *mode = PREVIEW_CLEAR; return 1; }
    if (!_wcsicmp(token, L"default") || !_wcsicmp(token, L"gray") ||
        !_wcsicmp(token, L"grey") || !_wcsicmp(token, L"windows")) { *mode = PREVIEW_WINDOWS; return 1; }
    DWORD rgb = 0;
    if (ParseHex(token, &rgb)) { *mode = PREVIEW_COLOR; *color = rgb; return 1; }
    return -1;
}

static int ParseModeArg(LPCWSTR cmd, DWORD* mode)
{
    wchar_t token[16];
    if (ValueAfter(cmd, L"--mode", token, _countof(token))) {
        if (!_wcsicmp(token, L"lite")) { *mode = MODE_LITE; return 1; }
        if (!_wcsicmp(token, L"full")) { *mode = MODE_FULL; return 1; }
        return -1;
    }
    if (HasArg(cmd, L"--full")) { *mode = MODE_FULL; return 1; }
    if (HasArg(cmd, L"--lite")) { *mode = MODE_LITE; return 1; }
    return 0;
}

static const wchar_t* DescribeMode(DWORD mode)
{
    return mode == MODE_FULL ? L"full (minimal tray app)" : L"lite (apply and exit)";
}

// --- Win32 fallback dialog ---------------------------------------------------------------------

static BarSettings g_cfg;
static bool g_startup = true;
static HBRUSH g_darkBrush = nullptr;
static constexpr COLORREF kDarkBg = RGB(32, 32, 32);
static constexpr COLORREF kDarkText = RGB(255, 255, 255);
typedef BOOL (WINAPI* PFN_ALLOW_DARK)(HWND, BOOL);
static PFN_ALLOW_DARK g_allowDark = nullptr;

static void InitDarkMode()
{
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    auto setPreferred = (int(WINAPI*)(int))GetProcAddress(ux, MAKEINTRESOURCEA(135));
    g_allowDark = (PFN_ALLOW_DARK)GetProcAddress(ux, MAKEINTRESOURCEA(133));
    if (!setPreferred || !g_allowDark) { g_allowDark = nullptr; return; }
    setPreferred(2);
    g_darkBrush = CreateSolidBrush(kDarkBg);
}

static BOOL CALLBACK DarkenChild(HWND child, LPARAM)
{
    if (g_allowDark) g_allowDark(child, TRUE);
    SetWindowTheme(child, L"DarkMode_Explorer", nullptr);
    return TRUE;
}

static void DarkenDialog(HWND dlg)
{
    if (!g_darkBrush) return;
    const BOOL on = TRUE;
    DwmSetWindowAttribute(dlg, DWMWA_USE_IMMERSIVE_DARK_MODE, &on, sizeof(on));
    if (g_allowDark) g_allowDark(dlg, TRUE);
    SetWindowTheme(dlg, L"DarkMode_Explorer", nullptr);
    EnumChildWindows(dlg, DarkenChild, 0);
}

static void SetColourEdit(HWND dlg, int id, DWORD rgb)
{
    wchar_t hex[16];
    _snwprintf_s(hex, _countof(hex), _TRUNCATE, L"%06X", (unsigned)(rgb & 0xFFFFFFu));
    SetDlgItemTextW(dlg, id, hex);
}

static bool ReadColourEdit(HWND dlg, int id, DWORD* rgb)
{
    wchar_t hex[16] = {};
    GetDlgItemTextW(dlg, id, hex, _countof(hex));
    return ParseHex(hex, rgb);
}

static void SetOpacityEdit(HWND dlg, int id, DWORD value)
{
    wchar_t buf[16];
    _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%lu", (unsigned)value);
    SetDlgItemTextW(dlg, id, buf);
}

static bool ReadOpacityEdit(HWND dlg, int id, DWORD* out)
{
    wchar_t buf[16] = {};
    GetDlgItemTextW(dlg, id, buf, _countof(buf));
    return ParsePercent(buf, out);
}

static COLORREF ToColorRef(DWORD rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }
static DWORD FromColorRef(COLORREF c) { return ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | (DWORD)GetBValue(c); }

static INT_PTR CALLBACK SetupProc(HWND dlg, UINT msg, WPARAM wp, LPARAM)
{
    switch (msg) {
    case WM_INITDIALOG: {
        DarkenDialog(dlg);

        const HWND shapeCb = GetDlgItem(dlg, IDC_SHAPE_COMBO);
        SendMessageW(shapeCb, CB_ADDSTRING, 0, (LPARAM)L"Windows");
        SendMessageW(shapeCb, CB_ADDSTRING, 0, (LPARAM)L"Floating");
        SendMessageW(shapeCb, CB_ADDSTRING, 0, (LPARAM)L"Islands");
        SendMessageW(shapeCb, CB_SETCURSEL, g_cfg.shape <= SHAPE_ISLANDS ? g_cfg.shape : 0, 0);

        const HWND matCb = GetDlgItem(dlg, IDC_MATERIAL_COMBO);
        SendMessageW(matCb, CB_ADDSTRING, 0, (LPARAM)L"Windows");
        SendMessageW(matCb, CB_ADDSTRING, 0, (LPARAM)L"Clear");
        SendMessageW(matCb, CB_ADDSTRING, 0, (LPARAM)L"Acrylic");
        SendMessageW(matCb, CB_ADDSTRING, 0, (LPARAM)L"Tinted");
        SendMessageW(matCb, CB_ADDSTRING, 0, (LPARAM)L"Solid");
        SendMessageW(matCb, CB_SETCURSEL, g_cfg.material <= MATERIAL_SOLID ? g_cfg.material : MATERIAL_CLEAR, 0);

        CheckRadioButton(dlg, IDC_TASKBAR_CLEAR, IDC_TASKBAR_COLOR,
                         g_cfg.material == MATERIAL_SOLID ? IDC_TASKBAR_COLOR : IDC_TASKBAR_CLEAR);
        SetColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, g_cfg.taskbarColor);
        SetOpacityEdit(dlg, IDC_OPACITY_EDIT, g_cfg.taskbarOpacity);
        CheckDlgButton(dlg, IDC_SEPARATOR, g_cfg.removeSeparator ? BST_CHECKED : BST_UNCHECKED);

        const int preview = g_cfg.previewMode == PREVIEW_CLEAR ? IDC_PREVIEW_CLEAR
                          : g_cfg.previewMode == PREVIEW_COLOR ? IDC_PREVIEW_COLOR
                          : IDC_PREVIEW_GRAY;
        CheckRadioButton(dlg, IDC_PREVIEW_CLEAR, IDC_PREVIEW_COLOR, preview);
        SetColourEdit(dlg, IDC_PREVIEW_COLOR_EDIT, g_cfg.previewColor);
        SetOpacityEdit(dlg, IDC_PREVIEW_OPACITY_EDIT, g_cfg.previewOpacity);

        CheckDlgButton(dlg, IDC_STARTUP, g_startup ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, IDC_MODE_LITE, IDC_FULL_MODE,
                         g_cfg.runMode == MODE_FULL ? IDC_FULL_MODE : IDC_MODE_LITE);
        return TRUE;
    }

    case WM_CTLCOLORDLG:
        return g_darkBrush ? (INT_PTR)g_darkBrush : FALSE;
    case WM_CTLCOLOREDIT:
        if (g_darkBrush) { SetTextColor((HDC)wp, kDarkText); SetBkColor((HDC)wp, kDarkBg); SetBkMode((HDC)wp, OPAQUE); return (INT_PTR)g_darkBrush; }
        return FALSE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (g_darkBrush) { SetTextColor((HDC)wp, kDarkText); SetBkColor((HDC)wp, kDarkBg); SetBkMode((HDC)wp, TRANSPARENT); return (INT_PTR)g_darkBrush; }
        return FALSE;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_TASKBAR_COLOR_PICK: {
            if (HIWORD(wp) != BN_CLICKED) return TRUE;
            DWORD rgb = g_cfg.taskbarColor;
            ReadColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, &rgb);
            COLORREF custom[16] = {};
            CHOOSECOLORW cc = { sizeof(cc), dlg, nullptr, ToColorRef(rgb), custom, CC_FULLOPEN | CC_RGBINIT };
            if (ChooseColorW(&cc)) {
                g_cfg.taskbarColor = FromColorRef(cc.rgbResult);
                SetColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, g_cfg.taskbarColor);
                SendDlgItemMessageW(dlg, IDC_MATERIAL_COMBO, CB_SETCURSEL, MATERIAL_SOLID, 0);
                CheckRadioButton(dlg, IDC_TASKBAR_CLEAR, IDC_TASKBAR_COLOR, IDC_TASKBAR_COLOR);
            }
            return TRUE;
        }
        case IDC_PREVIEW_COLOR_PICK: {
            if (HIWORD(wp) != BN_CLICKED) return TRUE;
            DWORD rgb = g_cfg.previewColor;
            ReadColourEdit(dlg, IDC_PREVIEW_COLOR_EDIT, &rgb);
            COLORREF custom[16] = {};
            CHOOSECOLORW cc = { sizeof(cc), dlg, nullptr, ToColorRef(rgb), custom, CC_FULLOPEN | CC_RGBINIT };
            if (ChooseColorW(&cc)) {
                g_cfg.previewColor = FromColorRef(cc.rgbResult);
                SetColourEdit(dlg, IDC_PREVIEW_COLOR_EDIT, g_cfg.previewColor);
                CheckRadioButton(dlg, IDC_PREVIEW_CLEAR, IDC_PREVIEW_COLOR, IDC_PREVIEW_COLOR);
            }
            return TRUE;
        }
        case IDOK: {
            const LRESULT shapeSel = SendDlgItemMessageW(dlg, IDC_SHAPE_COMBO, CB_GETCURSEL, 0, 0);
            const LRESULT matSel = SendDlgItemMessageW(dlg, IDC_MATERIAL_COMBO, CB_GETCURSEL, 0, 0);
            g_cfg.shape = (shapeSel >= 0 && shapeSel <= SHAPE_ISLANDS) ? (DWORD)shapeSel : SHAPE_WINDOWS;
            g_cfg.material = (matSel >= 0 && matSel <= MATERIAL_SOLID) ? (DWORD)matSel : MATERIAL_CLEAR;

            if (g_cfg.material == MATERIAL_SOLID) {
                DWORD rgb = g_cfg.taskbarColor, opacity = g_cfg.taskbarOpacity;
                if (!ReadColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, &rgb)) {
                    MessageBoxW(dlg, L"Enter a 6-digit hex colour for the taskbar.", L"LiteTaskbar", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                if (!ReadOpacityEdit(dlg, IDC_OPACITY_EDIT, &opacity)) {
                    MessageBoxW(dlg, L"Opacity must be 0 to 100.", L"LiteTaskbar", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                g_cfg.taskbarColor = rgb & 0xFFFFFF;
                g_cfg.taskbarOpacity = opacity;
            }

            const bool wantPreviewColor = IsDlgButtonChecked(dlg, IDC_PREVIEW_COLOR) == BST_CHECKED;
            if (wantPreviewColor) {
                DWORD prgb = g_cfg.previewColor, pop = g_cfg.previewOpacity;
                if (!ReadColourEdit(dlg, IDC_PREVIEW_COLOR_EDIT, &prgb) || !ReadOpacityEdit(dlg, IDC_PREVIEW_OPACITY_EDIT, &pop)) {
                    MessageBoxW(dlg, L"Enter a valid 6-digit hex colour and opacity (0-100) for hover preview.", L"LiteTaskbar", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                g_cfg.previewColor = prgb & 0xFFFFFF;
                g_cfg.previewOpacity = pop;
            }

            g_cfg.removeSeparator = IsDlgButtonChecked(dlg, IDC_SEPARATOR) == BST_CHECKED;
            g_cfg.previewMode = IsDlgButtonChecked(dlg, IDC_PREVIEW_CLEAR) == BST_CHECKED ? PREVIEW_CLEAR
                              : wantPreviewColor ? PREVIEW_COLOR : PREVIEW_WINDOWS;
            g_cfg.runMode = IsDlgButtonChecked(dlg, IDC_FULL_MODE) == BST_CHECKED ? MODE_FULL : MODE_LITE;
            g_startup = IsDlgButtonChecked(dlg, IDC_STARTUP) == BST_CHECKED;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static bool ShowSetup(HINSTANCE inst)
{
    InitDarkMode();
    const bool ok = DialogBoxParamW(inst, MAKEINTRESOURCEW(IDD_SETUP), nullptr, SetupProc, 0) == IDOK;
    if (g_darkBrush) { DeleteObject(g_darkBrush); g_darkBrush = nullptr; }
    return ok;
}

// --- taskbar window level & TAP injection ------------------------------------------------------

static int CollectTaskbars(HWND* out, int maxCount)
{
    int n = 0;
    HWND h = FindWindowW(TRAY_CLASS, nullptr);
    if (h && n < maxCount) out[n++] = h;
    h = nullptr;
    while (n < maxCount && (h = FindWindowExW(nullptr, h, SECONDARY_TRAY_CLASS, nullptr)) != nullptr)
        out[n++] = h;
    return n;
}

static void ApplyWindowLevel(HWND* bars, int count, const BarSettings& s, bool restoring)
{
    auto swca = (PFN_SWCA)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute");
    const bool clearBackdrop = !restoring && s.NeedsClearSurface();
    const DWORD borderColor = (!restoring && (s.shape != SHAPE_WINDOWS || s.removeSeparator)) ? kColorNone : kColorDefault;

    for (int i = 0; i < count; i++) {
        if (swca && clearBackdrop) {
            ACCENT_POLICY ap = { 2 /*ACCENT_ENABLE_TRANSPARENTGRADIENT*/, 2, 0x00000000, 0 };
            WCAD d = { 19 /*WCA_ACCENT_POLICY*/, &ap, sizeof(ap) };
            swca(bars[i], &d);
        }
        DwmSetWindowAttribute(bars[i], DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
    }
}

static void GrantAppContainers(const wchar_t* object, SE_OBJECT_TYPE type, DWORD rights)
{
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &sid)) return;

    PACL oldDacl = nullptr, newDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD rc = GetNamedSecurityInfoW(object, type, DACL_SECURITY_INFORMATION, nullptr, nullptr, &oldDacl, nullptr, &sd);
    if (rc == ERROR_SUCCESS) {
        EXPLICIT_ACCESSW ea = {};
        ea.grfAccessPermissions = rights;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = (LPWSTR)sid;
        rc = SetEntriesInAclW(1, &ea, oldDacl, &newDacl);
        if (rc == ERROR_SUCCESS) {
            SetNamedSecurityInfoW((LPWSTR)object, type, DACL_SECURITY_INFORMATION, nullptr, nullptr, newDacl, nullptr);
            LocalFree(newDacl);
        }
        LocalFree(sd);
    }
    LocalFree(sid);
}

static DWORD BuildMark(HANDLE process, const BYTE* module)
{
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    SIZE_T n = 0;
    if (!ReadProcessMemory(process, module, &dos, sizeof dos, &n) || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    if (!ReadProcessMemory(process, module + dos.e_lfanew, &nt, sizeof nt, &n) || nt.Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt.FileHeader.TimeDateStamp;
}

struct Loaded { bool ours, other; };

static Loaded FindDll(HANDLE explorer, DWORD mark)
{
    Loaded found = {};
    HANDLE snap;
    while ((snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetProcessId(explorer))) == INVALID_HANDLE_VALUE &&
           GetLastError() == ERROR_BAD_LENGTH) {}
    if (snap == INVALID_HANDLE_VALUE) return { false, true };
    MODULEENTRY32W m = { sizeof m };
    for (BOOL more = Module32FirstW(snap, &m); more; more = Module32NextW(snap, &m))
        if (!lstrcmpiW(m.szModule, kDllName))
            (BuildMark(explorer, m.modBaseAddr) == mark ? found.ours : found.other) = true;
    CloseHandle(snap);
    return found;
}

static HWND TapWindow() { return FindWindowW(TAP_WINDOW_CLASS, nullptr); }

static bool UnloadTap(HANDLE explorer, DWORD mark)
{
    if (const HWND w = TapWindow()) PostMessageW(w, TAP_UNLOAD, 0, 0);
    if (const HWND sw = FindWindowW(SHELL_TAP_WINDOW_CLASS, nullptr)) PostMessageW(sw, TAP_UNLOAD, 0, 0);
    for (int i = 0; i < 80; i++) {
        const Loaded now = FindDll(explorer, mark);
        if (!now.ours && !now.other) return true;
        if (!TapWindow() && i > 20) return false;
        if (WaitForSingleObject(explorer, 50) == WAIT_OBJECT_0) return true;
    }
    return false;
}

static bool InjectTap(HMODULE dll, HWND tray)
{
    const auto proc = (HOOKPROC)GetProcAddress(dll, "TapHookProc");
    const HHOOK hook = proc ? SetWindowsHookExW(WH_CALLWNDPROC, proc, dll, GetWindowThreadProcessId(tray, nullptr)) : nullptr;
    if (!hook) {
        LOG(L"could not hook taskbar (%lu)", GetLastError());
        return false;
    }
    DWORD_PTR r = 0;
    SendMessageTimeoutW(tray, WM_NULL, TAP_PING, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &r);
    UnhookWindowsHookEx(hook);
    return TapWindow() != nullptr;
}

static HWND WaitForTaskbar(bool wait)
{
    if (!wait) return FindWindowW(TRAY_CLASS, nullptr);
    HWND tray = nullptr;
    for (int i = 0; i < 240; i++) {
        tray = FindWindowW(TRAY_CLASS, nullptr);
        if (tray && FindWindowExW(tray, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr))
            return tray;
        Sleep(250);
    }
    return tray;
}

static HMODULE g_tapMod = nullptr;
static DWORD g_tapMark = 0;
static bool g_aclsGranted = false;

static bool EnsureTapLoaded(bool needMenuAcls)
{
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    while (n && path[n - 1] != L'\\') n--;
    if (wcscpy_s(path + n, MAX_PATH - n, kDllName) != 0) return false;

    if (needMenuAcls && !g_aclsGranted) {
        GrantAppContainers(path, SE_FILE_OBJECT, GENERIC_READ | GENERIC_EXECUTE);
        GrantAppContainers(L"CURRENT_USER\\Software\\LiteTaskbar", SE_REGISTRY_KEY, KEY_READ);
        g_aclsGranted = true;
    }

    if (g_tapMod) return true;
    g_tapMod = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!g_tapMod) {
        LOG(L"LoadLibrary(%s) failed (%lu)", path, GetLastError());
        return false;
    }
    g_tapMark = BuildMark(GetCurrentProcess(), (const BYTE*)g_tapMod);
    return true;
}

// Applies window-level attributes and injects/reloads (or unloads) the TAP.
// Returns true on success.
static bool ApplyLook(const BarSettings& cfg, bool waitForTaskbar, bool forceOff = false)
{
    const bool wanted = !forceOff && !cfg.WindowsLook();
    const HWND tray = WaitForTaskbar(wanted && waitForTaskbar);
    if (!tray) {
        LOG(L"taskbar not found");
        return !wanted;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(tray, &pid);
    HANDLE explorer = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid);
    if (!explorer) {
        LOG(L"OpenProcess(explorer) failed (%lu)", GetLastError());
        return false;
    }

    HWND bars[16];
    const int barCount = CollectTaskbars(bars, 16);

    const bool loaded = EnsureTapLoaded(wanted && cfg.menuColor);
    const Loaded there = FindDll(explorer, g_tapMark);
    const bool clash = there.other || (there.ours && !TapWindow());

    if (!wanted || clash) {
        const bool gone = UnloadTap(explorer, g_tapMark);
        if (!wanted) {
            ApplyWindowLevel(bars, barCount, cfg, true);
            CloseHandle(explorer);
            LOG(gone ? L"Windows look restored and TAP unloaded" : L"Windows look restored (older DLL waits for explorer restart)");
            return true;
        }
        if (!gone && FindDll(explorer, g_tapMark).other) {
            LOG(L"older DLL in explorer; new build applies after explorer restarts");
            CloseHandle(explorer);
            return false;
        }
    }

    if (!loaded) {
        CloseHandle(explorer);
        return false;
    }

    ApplyWindowLevel(bars, barCount, cfg, false);

    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, TAP_READY_EVENT);
    if (!ready) {
        CloseHandle(explorer);
        return false;
    }
    ResetEvent(ready);

    bool ok = false;
    if (const HWND w = TapWindow()) {
        PostMessageW(w, TAP_APPLY, 0, 0);
        ok = WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0;
        LOG(ok ? L"re-applied to live TAP" : L"live TAP did not answer");
    } else {
        for (int tries = 0; tries < 3 && !ok; tries++) {
            ResetEvent(ready);
            if (InjectTap(g_tapMod, tray)) {
                for (int i = 0; i < 50 && TapWindow(); i++) {
                    if (WaitForSingleObject(ready, 100) == WAIT_OBJECT_0) {
                        ok = true;
                        break;
                    }
                }
            }
            if (!ok) {
                LOG(L"try %d: TAP did not signal ready", tries + 1);
                if (!UnloadTap(explorer, g_tapMark)) break;
                if (WaitForSingleObject(explorer, 0) == WAIT_OBJECT_0) break;
            }
        }
    }

    CloseHandle(ready);
    CloseHandle(explorer);

    // Re-apply window-level attributes once after attach in case shell reset accent.
    if (ok) ApplyWindowLevel(bars, barCount, cfg, false);
    LOG(ok ? L"applied" : L"failed to apply");
    return ok;
}

// --- startup Run entry (HKCU, no admin) --------------------------------------------------------

static constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr const wchar_t* kRunValue = L"LiteTaskbar";
static constexpr const wchar_t* kLegacyRun1 = L"TaskbarLite";
static constexpr const wchar_t* kLegacyRun2 = L"ClearTaskbar";

static bool ReadRunEntry(const wchar_t* name, wchar_t* out, DWORD cch)
{
    DWORD size = cch * sizeof(wchar_t), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, name, RRF_RT_REG_SZ, &type, out, &size) == ERROR_SUCCESS;
}

static bool HasRunEntry()
{
    wchar_t existing[MAX_PATH + 32] = {};
    return ReadRunEntry(kRunValue, existing, _countof(existing)) ||
           ReadRunEntry(kLegacyRun1, existing, _countof(existing)) ||
           ReadRunEntry(kLegacyRun2, existing, _countof(existing));
}

static bool EnsureRunEntry(DWORD runMode)
{
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;

    const wchar_t* suffix = runMode == MODE_FULL ? L"--background" : L"--startup";
    wchar_t quoted[MAX_PATH + 40];
    if (swprintf_s(quoted, L"\"%s\" %s", exe, suffix) < 0) return false;

    wchar_t existing[MAX_PATH + 32] = {};
    if (ReadRunEntry(kRunValue, existing, _countof(existing)) && wcscmp(existing, quoted) == 0) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun1);
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun2);
        return true;
    }

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExW(key, kRunValue, 0, REG_SZ, (const BYTE*)quoted,
                                   (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) return false;

    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun1);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun2);
    return true;
}

static bool RemoveRunEntry()
{
    const LONG rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun1);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun2);
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

// --- WinUI 3 setup app launcher ----------------------------------------------------------------

static bool g_setupAppBroken = false;
static constexpr const wchar_t* kSetupReadyEventName = L"Local\\LiteTaskbarSetupReady";

static bool LaunchSetupApp()
{
    wchar_t base[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, base, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(base, L'\\');
    if (!slash) return false;
    slash[1] = 0;

    // Look next to LiteTaskbar.exe first (release layout), then Setup\x64\Release (dev build layout).
    const wchar_t* const candidates[] = {
        L"LiteTaskbarSetup.exe",
        L"Setup\\x64\\Release\\LiteTaskbarSetup.exe",
    };
    wchar_t exe[MAX_PATH] = {};
    wchar_t workDir[MAX_PATH] = {};
    bool found = false;
    for (const wchar_t* rel : candidates) {
        if (wcscpy_s(exe, base) == 0 && wcscat_s(exe, rel) == 0 &&
            GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES) {
            wcscpy_s(workDir, exe);
            if (wchar_t* s = wcsrchr(workDir, L'\\')) *s = 0;
            found = true;
            break;
        }
    }
    if (!found) return false;

    wchar_t cmd[MAX_PATH + 8];
    if (swprintf_s(cmd, L"\"%s\"", exe) < 0) return false;

    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, kSetupReadyEventName);
    if (ready) ResetEvent(ready);

    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, workDir, &si, &pi)) {
        LOG(L"could not start %s (%lu)", exe, GetLastError());
        if (ready) CloseHandle(ready);
        g_setupAppBroken = true;
        return false;
    }
    CloseHandle(pi.hThread);

    bool shown = false;
    if (ready) {
        shown = WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0;
        CloseHandle(ready);
    } else {
        shown = WaitForInputIdle(pi.hProcess, 15000) == 0;
    }
    if (!shown) {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        LOG(L"LiteTaskbarSetup.exe did not show (0x%08lX)", code);
        g_setupAppBroken = true;
    }
    CloseHandle(pi.hProcess);
    return shown;
}

static void OpenSetup()
{
    if (LaunchSetupApp()) return;
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return;
    ShellExecuteW(nullptr, L"open", exe, L"--setup --builtin", nullptr, SW_SHOWNORMAL);
}

// --- full mode: minimal tray app (0% CPU idle, working-set trimmed) ----------------------------

static HICON g_trayIcon = nullptr;
static bool g_trayAdded = false;
static BarSettings g_bgCfg;

static void TrimWorkingSet()
{
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void TrayAdd(HWND hwnd)
{
    if (g_trayAdded) {
        NOTIFYICONDATAW del = { sizeof(del), hwnd, kTrayId };
        Shell_NotifyIconW(NIM_DELETE, &del);
        g_trayAdded = false;
    }
    if (!g_trayIcon) g_trayIcon = LoadIconW(nullptr, IDI_APPLICATION);
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallback;
    nid.hIcon = g_trayIcon;
    wcscpy_s(nid.szTip, L"LiteTaskbar - full mode");
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
}

static void TrayRemove(HWND hwnd)
{
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid = { sizeof(nid), hwnd, kTrayId };
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}

static bool StartBackgroundProcess()
{
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t cmdline[MAX_PATH + 32];
    if (swprintf_s(cmdline, L"\"%s\" --background", exe) < 0) return false;

    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe, cmdline, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        LOG(L"[bg] could not start tray app (%lu)", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool StopBackgroundInstance()
{
    HWND hwnd = FindWindowW(kBackgroundClass, nullptr);
    if (!hwnd) return false;
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    for (int i = 0; i < 30; i++) {
        if (!IsWindow(hwnd)) return true;
        Sleep(100);
    }
    return !IsWindow(hwnd);
}

enum { IDM_OPEN_SETUP = 1, IDM_APPLY, IDM_LITE, IDM_FULL, IDM_OFF, IDM_EXIT };

static void TrayMenu(HWND hwnd)
{
    POINT pt = {};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, IDM_OPEN_SETUP, L"Open setup");
    AppendMenuW(menu, MF_STRING, IDM_APPLY, L"Apply now");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_bgCfg.runMode == MODE_LITE ? MF_CHECKED : 0),
                IDM_LITE, L"Lite mode (apply and exit)");
    AppendMenuW(menu, MF_STRING | (g_bgCfg.runMode == MODE_FULL ? MF_CHECKED : 0),
                IDM_FULL, L"Full mode (stay in tray)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_OFF, L"Restore Windows default");
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit for now");

    SetForegroundWindow(hwnd);
    const int cmd = (int)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                        pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case IDM_OPEN_SETUP:
        OpenSetup();
        break;
    case IDM_APPLY:
        g_bgCfg = LoadSettings();
        if (!ApplyLook(g_bgCfg, false)) SetTimer(hwnd, kRetryTimer, 3000, nullptr);
        TrimWorkingSet();
        break;
    case IDM_LITE:
        g_bgCfg.runMode = MODE_LITE;
        SaveSettings(g_bgCfg);
        if (HasRunEntry()) EnsureRunEntry(MODE_LITE);
        DestroyWindow(hwnd);
        break;
    case IDM_FULL:
        g_bgCfg.runMode = MODE_FULL;
        SaveSettings(g_bgCfg);
        if (HasRunEntry()) EnsureRunEntry(MODE_FULL);
        if (!ApplyLook(g_bgCfg, false)) SetTimer(hwnd, kRetryTimer, 3000, nullptr);
        TrimWorkingSet();
        break;
    case IDM_OFF:
        ApplyLook(g_bgCfg, false, true);
        DestroyWindow(hwnd);
        break;
    case IDM_EXIT:
        DestroyWindow(hwnd);
        break;
    }
}

static LRESULT CALLBACK BackgroundProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        TrayAdd(hwnd);
        if (!g_trayAdded) SetTimer(hwnd, kTrayTimer, 1000, nullptr);
        return 0;
    case WM_TIMER:
        if (wp == kRetryTimer) {
            if (ApplyLook(g_bgCfg, false)) { KillTimer(hwnd, kRetryTimer); TrimWorkingSet(); }
            return 0;
        }
        if (wp == kTrayTimer) {
            TrayAdd(hwnd);
            if (g_trayAdded) KillTimer(hwnd, kTrayTimer);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kRetryTimer);
        KillTimer(hwnd, kTrayTimer);
        TrayRemove(hwnd);
        PostQuitMessage(0);
        return 0;
    default:
        if (g_taskbarCreated && msg == g_taskbarCreated) {
            LOG(L"[bg] Explorer restarted - re-applying");
            TrayAdd(hwnd);
            if (!g_trayAdded) SetTimer(hwnd, kTrayTimer, 1000, nullptr);
            g_bgCfg = LoadSettings();
            if (g_bgCfg.runMode != MODE_FULL) { DestroyWindow(hwnd); return 0; }
            SetTimer(hwnd, kRetryTimer, 1500, nullptr);
            return 0;
        }
        break;
    }

    if (msg == kTrayCallback) {
        switch (LOWORD(lp)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            OpenSetup();
            return 0;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            TrayMenu(hwnd);
            return 0;
        }
        return 0;
    }

    if (msg == kTrayReload) {
        g_bgCfg = LoadSettings();
        if (g_bgCfg.runMode != MODE_FULL) { DestroyWindow(hwnd); return 0; }
        if (!ApplyLook(g_bgCfg, false)) SetTimer(hwnd, kRetryTimer, 3000, nullptr);
        TrimWorkingSet();
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int RunBackground(HINSTANCE inst)
{
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kBackgroundMutex);
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = nullptr;
        for (int i = 0; i < 20 && !existing; i++) {
            existing = FindWindowW(kBackgroundClass, nullptr);
            if (!existing) Sleep(100);
        }
        if (existing) PostMessageW(existing, kTrayReload, 0, 0);
        CloseHandle(mutex);
        return 0;
    }

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = BackgroundProc;
    wc.hInstance = inst;
    wc.lpszClassName = kBackgroundClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) { CloseHandle(mutex); return 1; }

    HWND hwnd = CreateWindowExW(0, kBackgroundClass, L"LiteTaskbar", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!hwnd) { CloseHandle(mutex); return 1; }

    g_bgCfg = LoadSettings();
    if (g_bgCfg.runMode != MODE_FULL) {
        DestroyWindow(hwnd);
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return 0;
    }
    if (HasRunEntry()) EnsureRunEntry(MODE_FULL);

    LOG(L"[bg] started (pid %lu)", GetCurrentProcessId());
    if (!ApplyLook(g_bgCfg, true)) SetTimer(hwnd, kRetryTimer, 3000, nullptr);
    TrimWorkingSet();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}

// --- feedback ----------------------------------------------------------------------------------

static bool g_console = false;

static void SetupFeedback()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* f = nullptr;
    if (freopen_s(&f, "CONOUT$", "w", stdout) != 0 || !f) return;
    freopen_s(&f, "CONOUT$", "w", stderr);
    g_console = true;
}

static void Feedback(const wchar_t* text, bool warning)
{
    if (g_console) {
        wprintf(L"%ls\n", text);
        fflush(stdout);
        return;
    }
    MessageBoxW(nullptr, text, L"LiteTaskbar", MB_OK | (warning ? MB_ICONWARNING : MB_ICONINFORMATION));
}

static void ClearLog()
{
    wchar_t path[MAX_PATH + 32];
    if (GetTempPathW(MAX_PATH, path)) {
        wcscat_s(path, LOG_FILE);
        DeleteFileW(path);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmdLine, int)
{
    const bool uninstall      = HasArg(cmdLine, L"--uninstall");
    const bool off            = HasArg(cmdLine, L"--off");
    const bool setupWanted    = HasArg(cmdLine, L"--setup");
    const bool confirm        = HasArg(cmdLine, L"--install");
    const bool startupRun     = HasArg(cmdLine, L"--startup");
    const bool background     = HasArg(cmdLine, L"--background");
    const bool stopBackground = HasArg(cmdLine, L"--stop-background");

    if (uninstall || confirm || setupWanted || stopBackground || off) SetupFeedback();

    if (stopBackground) {
        const bool wasRunning = FindWindowW(kBackgroundClass, nullptr) != nullptr;
        StopBackgroundInstance();
        Feedback(wasRunning ? L"LiteTaskbar tray app stopped." : L"LiteTaskbar is not running in the tray.", false);
        return 0;
    }

    if (background) {
        LOG(L"---- background start (pid %lu)", GetCurrentProcessId());
        return RunBackground(inst);
    }

    if (off) {
        StopBackgroundInstance();
        const BarSettings cfg = LoadSettings();
        const bool ok = ApplyLook(cfg, false, true);
        return ok ? 0 : 3;
    }

    if (uninstall) {
        StopBackgroundInstance();
        const BarSettings cfg = LoadSettings();
        ApplyLook(cfg, false, true);
        const bool ok = RemoveRunEntry();
        Feedback(ok ? L"Startup entry removed, tray app stopped, and Windows' taskbar look restored.\r\n"
                      L"LiteTaskbar no longer starts with Windows."
                    : L"Could not remove the startup entry.", !ok);
        return ok ? 0 : 1;
    }

    ClearLog();
    LOG(L"---- start (pid %lu)", GetCurrentProcessId());

    BarSettings cfg = LoadSettings();
    bool dirty = false;
    bool anyCli = false;

    const int cliMode = ParseModeArg(cmdLine, &cfg.runMode);
    if (cliMode > 0) anyCli = dirty = true;

    const int cliPreview = ParsePreviewArg(cmdLine, &cfg.previewMode, &cfg.previewColor);
    if (cliPreview > 0) anyCli = dirty = true;

    wchar_t token[32];
    if (ValueAfter(cmdLine, L"--preview-opacity", token, _countof(token)) && ParsePercent(token, &cfg.previewOpacity))
        anyCli = dirty = true;

    if (ValueAfter(cmdLine, L"--shape", token, _countof(token))) {
        if (!_wcsicmp(token, L"windows")) { cfg.shape = SHAPE_WINDOWS; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"floating")) { cfg.shape = SHAPE_FLOATING; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"islands")) { cfg.shape = SHAPE_ISLANDS; anyCli = dirty = true; }
    }

    if (ValueAfter(cmdLine, L"--material", token, _countof(token))) {
        if (!_wcsicmp(token, L"windows")) { cfg.material = MATERIAL_WINDOWS; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"clear")) { cfg.material = MATERIAL_CLEAR; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"acrylic")) { cfg.material = MATERIAL_ACRYLIC; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"tinted")) { cfg.material = MATERIAL_TINTED; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"solid") || !_wcsicmp(token, L"color") || !_wcsicmp(token, L"colour")) {
            cfg.material = MATERIAL_SOLID; anyCli = dirty = true;
        }
    }

    if (ValueAfter(cmdLine, L"--tint", token, _countof(token))) {
        if (!_wcsicmp(token, L"accent")) { cfg.tintAccent = true; anyCli = dirty = true; }
        else if (ParseHex(token, &cfg.tintColor)) { cfg.tintAccent = false; anyCli = dirty = true; }
    }

    if (ValueAfter(cmdLine, L"--tint-strength", token, _countof(token)) && ParsePercent(token, &cfg.tintStrength))
        anyCli = dirty = true;

    if (ValueAfter(cmdLine, L"--taskbar", token, _countof(token))) {
        if (!_wcsicmp(token, L"clear")) {
            cfg.material = MATERIAL_CLEAR;
            anyCli = dirty = true;
        } else if (ParseHex(token, &cfg.taskbarColor)) {
            cfg.material = MATERIAL_SOLID;
            if (cfg.taskbarOpacity == 0) cfg.taskbarOpacity = 60;
            anyCli = dirty = true;
        }
    }

    if (ValueAfter(cmdLine, L"--opacity", token, _countof(token)) && ParsePercent(token, &cfg.taskbarOpacity)) {
        if (cfg.taskbarOpacity == 0) cfg.material = MATERIAL_CLEAR;
        else if (cfg.material == MATERIAL_CLEAR) cfg.material = MATERIAL_SOLID;
        anyCli = dirty = true;
    }

    if (ValueAfter(cmdLine, L"--separator", token, _countof(token))) {
        bool keep = false;
        if (ParseOnOff(token, &keep)) { cfg.removeSeparator = !keep; anyCli = dirty = true; }
    }

    if (ValueAfter(cmdLine, L"--indicator", token, _countof(token))) {
        if (!_wcsicmp(token, L"windows")) { cfg.indicator = INDICATOR_WINDOWS; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"wide")) { cfg.indicator = INDICATOR_WIDE; anyCli = dirty = true; }
        else if (!_wcsicmp(token, L"dot")) { cfg.indicator = INDICATOR_DOT; anyCli = dirty = true; }
    }

    if (ValueAfter(cmdLine, L"--time-only", token, _countof(token)) && ParseOnOff(token, &cfg.timeOnly))
        anyCli = dirty = true;

    if (ValueAfter(cmdLine, L"--semibold-clock", token, _countof(token)) && ParseOnOff(token, &cfg.semiboldClock))
        anyCli = dirty = true;

    if (ValueAfter(cmdLine, L"--menu", token, _countof(token))) {
        if (!_wcsicmp(token, L"default")) { cfg.menuColor = false; anyCli = dirty = true; }
        else if (ParseHex(token, &cfg.menuRgb)) { cfg.menuColor = true; anyCli = dirty = true; }
    }

    if (ValueAfter(cmdLine, L"--menu-opacity", token, _countof(token)) && ParsePercent(token, &cfg.menuOpacity))
        anyCli = dirty = true;

    // Open setup window on double-click or --setup
    const bool firstRun = !startupRun && !confirm && !anyCli && !HasArg(cmdLine, L"--apply");
    g_startup = HasRunEntry() || !cfg.exists;

    if (setupWanted || firstRun) {
        if (!HasArg(cmdLine, L"--builtin") && LaunchSetupApp()) {
            LOG(L"handed over to LiteTaskbarSetup.exe");
            return 0;
        }
        if (g_setupAppBroken)
            MessageBoxW(nullptr,
                        L"The LiteTaskbar setup window (LiteTaskbarSetup.exe) could not start.\r\n"
                        L"Keep every file from the release folder together.\r\n\r\n"
                        L"The basic fallback dialog will open instead.",
                        L"LiteTaskbar", MB_OK | MB_ICONWARNING);
        g_cfg = cfg;
        if (!ShowSetup(inst)) return 0;
        cfg = g_cfg;
        dirty = true;
    }

    if (dirty) SaveSettings(cfg);

    const bool startup = g_startup ? EnsureRunEntry(cfg.runMode) : RemoveRunEntry();

    bool ok = false;
    if (cfg.runMode == MODE_FULL) {
        const bool started = StartBackgroundProcess();
        ok = started || ApplyLook(cfg, true);
    } else {
        StopBackgroundInstance();
        ok = ApplyLook(cfg, true);
    }

    if (confirm) {
        wchar_t msg[600];
        const wchar_t* intro = !(ok && startup)
            ? L"Applied, but something failed - see %TEMP%\\LiteTaskbar.log\r\n\r\n"
            : cfg.runMode == MODE_FULL
                ? L"Applied, and enabled at startup.\r\n"
                  L"Full mode keeps one minimal tray icon so the look is restored automatically\r\n"
                  L"after Explorer restarts.\r\n\r\n"
                : L"Applied, and enabled at startup.\r\n"
                  L"Lite mode runs once at login, applies the look, and exits immediately -\r\n"
                  L"zero background processes stay running.\r\n\r\n";
        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"%lsRun mode: %ls", intro, DescribeMode(cfg.runMode));
        Feedback(msg, !(ok && startup));
    }

    return ok ? 0 : 3;
}
