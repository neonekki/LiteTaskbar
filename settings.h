// Shared settings for LiteTaskbar.exe, LiteTaskbarTap.dll, and LiteTaskbarSetup.exe.
// Stored in HKCU\Software\LiteTaskbar (REG_DWORD), with automatic fallback to legacy
// HKCU\Software\TaskbarLite and HKCU\Software\ClearTaskbar keys.
//
// Using HKCU registry values keeps reads zero-allocation and lets ShellExperienceHost.exe
// (AppContainer) read them with a single KEY_READ ACL grant.
#pragma once
#include <windows.h>

static constexpr const wchar_t* kCfgKey = L"Software\\LiteTaskbar";
static constexpr const wchar_t* kLegacyCfgKey1 = L"Software\\TaskbarLite";
static constexpr const wchar_t* kLegacyCfgKey2 = L"Software\\ClearTaskbar";

enum BarMaterial : DWORD {
    MATERIAL_WINDOWS = 0,
    MATERIAL_CLEAR   = 1,
    MATERIAL_ACRYLIC = 2,
    MATERIAL_TINTED  = 3,
    MATERIAL_SOLID   = 4,   // custom color + opacity (0..100%)
};

enum BarShape : DWORD {
    SHAPE_WINDOWS  = 0,
    SHAPE_FLOATING = 1,
    SHAPE_ISLANDS  = 2,
};

enum BarIndicator : DWORD {
    INDICATOR_WINDOWS = 0,
    INDICATOR_WIDE    = 1,
    INDICATOR_DOT     = 2,
};

enum BarPreview : DWORD {
    PREVIEW_CLEAR   = 0,
    PREVIEW_WINDOWS = 1,    // matches legacy TaskbarLite kPreviewGray = 1
    PREVIEW_COLOR   = 2,
};

enum RunMode : DWORD {
    MODE_LITE = 0,          // apply once and exit (zero background processes)
    MODE_FULL = 1,          // small tray app that restores after Explorer restarts
};

struct BarSettings {
    // Taskbar appearance
    DWORD material        = MATERIAL_CLEAR;
    DWORD shape           = SHAPE_WINDOWS;
    DWORD taskbarColor    = 0x000000;   // 0xRRGGBB (for MATERIAL_SOLID)
    DWORD taskbarOpacity  = 60;         // 0..100 (for MATERIAL_SOLID; 0 acts like clear)
    bool  tintAccent      = true;       // for MATERIAL_TINTED: true = Windows accent
    DWORD tintColor       = 0x0078D4;   // 0xRRGGBB (for MATERIAL_TINTED when !tintAccent)
    DWORD tintStrength    = 40;         // 0..100 (for MATERIAL_TINTED)
    bool  removeSeparator = true;       // hide 1px top separator line

    // Apps & clock
    DWORD indicator       = INDICATOR_WINDOWS;
    bool  timeOnly        = false;
    bool  semiboldClock   = false;

    // Hover preview popup
    DWORD previewMode     = PREVIEW_WINDOWS;
    DWORD previewColor    = 0x000000;
    DWORD previewOpacity  = 100;

    // Right-click menus (Explorer MenuFlyout + ShellExperienceHost jump lists)
    bool  menuColor       = false;      // false = Windows default
    DWORD menuRgb         = 0x202020;
    DWORD menuOpacity     = 100;

    // Host behaviour
    DWORD runMode         = MODE_LITE;
    bool  exists          = false;      // false until saved at least once

    bool OwnBar() const {
        return material != MATERIAL_WINDOWS || shape != SHAPE_WINDOWS;
    }

    bool NeedsClearSurface() const {
        return shape != SHAPE_WINDOWS || material == MATERIAL_CLEAR ||
               (material == MATERIAL_SOLID && taskbarOpacity < 100);
    }

    bool WindowsLook() const {
        return !OwnBar() && !removeSeparator &&
               indicator == INDICATOR_WINDOWS &&
               !timeOnly && !semiboldClock &&
               previewMode == PREVIEW_WINDOWS &&
               !menuColor;
    }
};

inline bool ReadDwordKey(const wchar_t* key, const wchar_t* name, DWORD* out)
{
    DWORD size = sizeof(*out), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, &type, out, &size) == ERROR_SUCCESS;
}

inline bool ReadDword(const wchar_t* name, DWORD* out)
{
    return ReadDwordKey(kCfgKey, name, out) ||
           ReadDwordKey(kLegacyCfgKey1, name, out) ||
           ReadDwordKey(kLegacyCfgKey2, name, out);
}

inline BarSettings LoadSettings()
{
    BarSettings s;
    DWORD v = 0;

    const bool hasMaterial = ReadDwordKey(kCfgKey, L"Material", &v);
    const bool hasLegacyPreview = ReadDword(L"PreviewMode", &s.previewMode);
    s.exists = hasMaterial || hasLegacyPreview;

    if (hasMaterial) {
        s.material = v <= MATERIAL_SOLID ? v : MATERIAL_CLEAR;
        if (ReadDwordKey(kCfgKey, L"TaskbarOpacity", &v)) s.taskbarOpacity = v > 100 ? 100 : v;
    } else {
        // Migrate legacy TaskbarLite/ClearTaskbar: opacity 0 = clear, >0 = solid color.
        DWORD legacyOpacity = 0;
        if (ReadDword(L"TaskbarOpacity", &legacyOpacity)) {
            if (legacyOpacity > 100) legacyOpacity = 100;
            if (legacyOpacity == 0) {
                s.material = MATERIAL_CLEAR;
                s.taskbarOpacity = 60;
            } else {
                s.material = MATERIAL_SOLID;
                s.taskbarOpacity = legacyOpacity;
            }
        }
    }

    if (ReadDword(L"TaskbarColor", &v)) s.taskbarColor = v & 0xFFFFFF;
    if (ReadDword(L"Shape", &v) && v <= SHAPE_ISLANDS) s.shape = v;
    if (ReadDword(L"TintAccent", &v)) s.tintAccent = v != 0;
    if (ReadDword(L"TintColor", &v)) s.tintColor = v & 0xFFFFFF;
    if (ReadDword(L"TintStrength", &v)) s.tintStrength = v > 100 ? 100 : v;
    if (ReadDword(L"RemoveSeparator", &v)) s.removeSeparator = v != 0;

    if (ReadDword(L"Indicator", &v) && v <= INDICATOR_DOT) s.indicator = v;
    if (ReadDword(L"TimeOnly", &v)) s.timeOnly = v != 0;
    if (ReadDword(L"SemiboldClock", &v)) s.semiboldClock = v != 0;

    if (s.previewMode != PREVIEW_CLEAR && s.previewMode != PREVIEW_COLOR)
        s.previewMode = PREVIEW_WINDOWS;
    if (ReadDword(L"PreviewColor", &v)) s.previewColor = v & 0xFFFFFF;
    if (ReadDword(L"PreviewOpacity", &v)) s.previewOpacity = v > 100 ? 100 : v;

    if (ReadDword(L"MenuMode", &v)) s.menuColor = v == 1;
    if (ReadDword(L"MenuColor", &v)) s.menuRgb = v & 0xFFFFFF;
    if (ReadDword(L"MenuOpacity", &v)) s.menuOpacity = v > 100 ? 100 : v;

    if (ReadDword(L"BackgroundMode", &v)) s.runMode = v ? MODE_FULL : MODE_LITE;

    return s;
}

inline bool SaveSettings(const BarSettings& s)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kCfgKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;

    auto set = [&](const wchar_t* name, DWORD val) -> bool {
        return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val)) == ERROR_SUCCESS;
    };

    const DWORD preview = (s.previewMode == PREVIEW_CLEAR || s.previewMode == PREVIEW_COLOR)
                              ? s.previewMode : PREVIEW_WINDOWS;
    bool ok = true;
    ok = set(L"Material", s.material <= MATERIAL_SOLID ? s.material : MATERIAL_CLEAR) && ok;
    ok = set(L"Shape", s.shape <= SHAPE_ISLANDS ? s.shape : SHAPE_WINDOWS) && ok;
    ok = set(L"TaskbarColor", s.taskbarColor & 0xFFFFFF) && ok;
    ok = set(L"TaskbarOpacity", s.taskbarOpacity > 100 ? 100 : s.taskbarOpacity) && ok;
    ok = set(L"TintAccent", s.tintAccent ? 1u : 0u) && ok;
    ok = set(L"TintColor", s.tintColor & 0xFFFFFF) && ok;
    ok = set(L"TintStrength", s.tintStrength > 100 ? 100 : s.tintStrength) && ok;
    ok = set(L"RemoveSeparator", s.removeSeparator ? 1u : 0u) && ok;
    ok = set(L"Indicator", s.indicator <= INDICATOR_DOT ? s.indicator : INDICATOR_WINDOWS) && ok;
    ok = set(L"TimeOnly", s.timeOnly ? 1u : 0u) && ok;
    ok = set(L"SemiboldClock", s.semiboldClock ? 1u : 0u) && ok;
    ok = set(L"PreviewMode", preview) && ok;
    ok = set(L"PreviewColor", s.previewColor & 0xFFFFFF) && ok;
    ok = set(L"PreviewOpacity", s.previewOpacity > 100 ? 100 : s.previewOpacity) && ok;
    ok = set(L"MenuMode", s.menuColor ? 1u : 0u) && ok;
    ok = set(L"MenuColor", s.menuRgb & 0xFFFFFF) && ok;
    ok = set(L"MenuOpacity", s.menuOpacity > 100 ? 100 : s.menuOpacity) && ok;
    ok = set(L"BackgroundMode", s.runMode == MODE_FULL ? 1u : 0u) && ok;

    RegCloseKey(key);
    return ok;
}
