// Windows theme, Fluent materials, color math, and taskbar plate layout rules.
// Standalone header-only (no external library dependency).
#pragma once
#include <windows.h>
#include <math.h>
#include <algorithm>
#include <vector>
#include "settings.h"

struct LiteMaterial {
    unsigned tint;           // 0xRRGGBB
    float tintOpacity, luminosity;
    unsigned solid;          // 0xRRGGBB
};

struct LiteLook {
    bool light = false;
    bool highContrast = false;
    bool transparency = true;
    unsigned accent = 0x60CDFF;       // 0xRRGGBB
    unsigned panelStroke = 0x66757575;// 0xAARRGGBB
    LiteMaterial panel = { 0x202020, .5f, .96f, 0x1C1C1C };
};

inline unsigned LiteMix(unsigned a, unsigned b, float t)
{
    unsigned out = 0;
    for (int s = 0; s <= 16; s += 8) {
        const float x = (float)((a >> s) & 255), y = (float)((b >> s) & 255);
        out |= (unsigned)(x + (y - x) * t + .5f) << s;
    }
    return out;
}

inline float LiteLuminance(unsigned rgb)
{
    float ch[3];
    for (int i = 0; i < 3; i++) {
        const float v = ((rgb >> (8 * i)) & 255) / 255.f;
        ch[i] = v <= .03928f ? v / 12.92f : powf((v + .055f) / 1.055f, 2.4f);
    }
    return .2126f * ch[2] + .7152f * ch[1] + .0722f * ch[0];
}

inline float LiteContrast(unsigned a, unsigned b)
{
    const float x = LiteLuminance(a), y = LiteLuminance(b);
    return x > y ? (x + .05f) / (y + .05f) : (y + .05f) / (x + .05f);
}

inline unsigned LiteReadable(unsigned rgb, unsigned on, bool light)
{
    unsigned out = rgb;
    for (int i = 1; i <= 10 && LiteContrast(out, on) < 4.5f; i++)
        out = LiteMix(rgb, light ? 0x000000 : 0xFFFFFF, i / 10.f);
    return out;
}

inline DWORD LiteRegDword(const wchar_t* key, const wchar_t* name, DWORD fallback)
{
    DWORD v = 0, size = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS ? v : fallback;
}

inline unsigned LiteAccentShade(const BYTE* palette, unsigned base, int shade, unsigned on, bool light)
{
    const BYTE* p = palette ? palette + shade * 4 : nullptr;
    unsigned rgb = p ? (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2] : 0;
    if (!rgb && (!base || base == 0x0078D4)) rgb = light ? 0x005FB8 : 0x60CDFF;
    return LiteReadable(rgb ? rgb : base, on, light);
}

inline bool LiteLookChanged(UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_SYSCOLORCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED) return true;
    return msg == WM_SETTINGCHANGE && (wp == SPI_SETHIGHCONTRAST ||
                                       (lp && !lstrcmpiW((const wchar_t*)lp, L"ImmersiveColorSet")));
}

inline void LiteLookLoad(LiteLook* out)
{
    HIGHCONTRASTW hc = { sizeof hc };
    out->highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);

    if (out->highContrast) {
        auto sys = [](int i) {
            const COLORREF c = GetSysColor(i);
            return (unsigned)GetRValue(c) << 16 | (unsigned)GetGValue(c) << 8 | GetBValue(c);
        };
        const unsigned back = sys(COLOR_WINDOW);
        out->transparency = false;
        out->light = LiteLuminance(back) > .5f;
        out->accent = sys(COLOR_HIGHLIGHT);
        out->panelStroke = 0xFF000000 | sys(COLOR_WINDOWTEXT);
        out->panel = { back, 1.f, 1.f, back };
        return;
    }

    bool winLight = false, transparency = true;
    HKEY pers = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_QUERY_VALUE, &pers) == ERROR_SUCCESS) {
        DWORD val = 0, sz = sizeof val;
        if (RegQueryValueExW(pers, L"SystemUsesLightTheme", nullptr, nullptr, (BYTE*)&val, &sz) == ERROR_SUCCESS)
            winLight = val != 0;
        sz = sizeof val;
        if (RegQueryValueExW(pers, L"EnableTransparency", nullptr, nullptr, (BYTE*)&val, &sz) == ERROR_SUCCESS)
            transparency = val != 0;
        RegCloseKey(pers);
    }

    out->light = winLight;
    out->transparency = transparency;
    out->panelStroke = 0x66757575;
    out->panel = winLight ? LiteMaterial{ 0xF3F3F3, 0.f, .9f, 0xEEEEEE }
                          : LiteMaterial{ 0x202020, .5f, .96f, 0x1C1C1C };

    BYTE pal[32];
    DWORD size = sizeof pal;
    const bool have = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette",
                                   RRF_RT_REG_BINARY, nullptr, pal, &size) == ERROR_SUCCESS && size == sizeof pal;
    const int sMain = out->light ? 4 : 1;
    unsigned base = 0;
    if (!have || (!(pal[sMain * 4] | pal[sMain * 4 + 1] | pal[sMain * 4 + 2]))) {
        const DWORD abgr = LiteRegDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0);
        base = (abgr & 255) << 16 | (abgr & 0xFF00) | (abgr >> 16 & 255);
    }
    out->accent = LiteAccentShade(have ? pal : nullptr, base, sMain, out->panel.solid, out->light);
}

// ---- Taskbar plate layout & fill

struct Span { float left, right; };

constexpr float kPlateSide = 8.f, kPlateTop = 4.f;

inline std::vector<Span> Islands(std::vector<Span> items, float width)
{
    std::sort(items.begin(), items.end(), [](Span a, Span b) { return a.left < b.left; });
    std::vector<Span> out;
    for (const Span& s : items) {
        if (s.right - s.left < 1.f || s.right <= 0.f || s.left >= width) continue;
        if (!out.empty() && s.left - out.back().right <= 24.f)
            out.back().right = (std::max)(out.back().right, s.right);
        else
            out.push_back(s);
    }
    for (Span& s : out)
        s = { (std::max)(kPlateSide, s.left - 2.f), (std::min)(width - kPlateSide, s.right + 2.f) };
    return out;
}

inline bool SameSpans(const std::vector<Span>& a, const std::vector<Span>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](Span x, Span y) { return fabsf(x.left - y.left) <= .5f && fabsf(x.right - y.right) <= .5f; });
}

struct PlateFill {
    enum Kind { NONE, ACRYLIC, SOLID } kind;
    LiteMaterial m;
    BYTE alpha = 255;       // for SOLID (supports custom opacity 0..100%)
};

inline PlateFill PlateFillFor(const BarSettings& s, const LiteLook& look)
{
    PlateFill f = { PlateFill::ACRYLIC, look.panel, 255 };
    if (look.highContrast) return { PlateFill::SOLID, f.m, 255 };
    if (s.material == MATERIAL_CLEAR) return { PlateFill::NONE, f.m, 0 };
    if (s.material == MATERIAL_SOLID) {
        if (s.taskbarOpacity == 0) return { PlateFill::NONE, f.m, 0 };
        f.kind = PlateFill::SOLID;
        f.m.solid = s.taskbarColor & 0xFFFFFF;
        f.alpha = (BYTE)((s.taskbarOpacity * 255) / 100);
        return f;
    }
    if (s.material == MATERIAL_TINTED) {
        const unsigned tint = LiteReadable(s.tintAccent ? look.accent : s.tintColor, look.light ? 0x000000 : 0xFFFFFF, !look.light);
        const float t = s.tintStrength / 100.f;
        f.m.tint = LiteMix(f.m.tint, tint, t);
        f.m.solid = LiteMix(f.m.solid, tint, t);
        f.m.tintOpacity += (.8f - f.m.tintOpacity) * t;
        f.m.luminosity += (.8f - f.m.luminosity) * t;
    }
    if (!look.transparency) f.kind = PlateFill::SOLID;
    return f;
}
