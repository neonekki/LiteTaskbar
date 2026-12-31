// LiteTaskbarTap.dll: the XAML diagnostics TAP that lives inside explorer.exe (and, only when
// right-click menu colouring is enabled, inside ShellExperienceHost.exe for app jump lists).
//
// Architecture:
//   - Attaches to XAML diagnostics from inside the target process via a one-shot WH_CALLWNDPROC
//     hook pinged by LiteTaskbar.exe.
//   - Releases every reported XAML handle via IXamlDiagnosticsTestHooks::UnregisterInstance
//     (batched 200 ms per XAML thread) so explorer.exe and ShellExperienceHost.exe never leak RAM.
//   - Disables Windows composition diagnostics (DisableCompositionDiag=1 via temporary IAT hook
//     during AdviseVisualTreeChange) to avoid extra overhead and composition corruption.
//   - Every write to a Windows XAML property goes through Set() with weak_ref tracking so all
//     changes are cleanly reversible (RestoreOthers) and closed elements are never pinned in RAM.
//   - Zero polling and zero idle timers: purely event-driven on visual tree mutations and theme
//     changes; LayoutUpdated is subscribed only in Islands mode and coalesced to ~60 Hz.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef GetCurrentTime
#include <commctrl.h>
#include <ocidl.h>
#include <xamlom.h>
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include "look.h"
#include "tap.h"

using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;
using Value = winrt::Windows::Foundation::IInspectable;
using winrt::Windows::Foundation::Point;
using winrt::Windows::Foundation::Rect;
using winrt::Windows::UI::Text::FontWeight;

// Undocumented XAML diagnostics interface used to release handles so explorer does not leak RAM.
struct __declspec(uuid("735941a2-3ee3-495a-8da9-972627003075")) IXamlDiagnosticsTestHooks : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UnregisterInstance(InstanceHandle handle) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetDispatcherQueueForObject(InstanceHandle handle, ::IInspectable** queue) = 0;
};

struct Written {
    winrt::weak_ref<DependencyObject> object;
    DependencyProperty property;
    Value before, ours;
    unsigned pass;
};

struct Bar {
    winrt::weak_ref<FrameworkElement> frame;
    FrameworkElement::Loaded_revoker loaded;
    FrameworkElement::Unloaded_revoker unloaded;
    FrameworkElement::SizeChanged_revoker sized;
    FrameworkElement::LayoutUpdated_revoker layout;
    Panel host{ nullptr };
    FrameworkElement row{ nullptr };
    FrameworkElement tray{ nullptr };
    UIElement trayHolder{ nullptr };
    double height = 48, inset = 4;

    std::vector<Border> plates;
    std::vector<Span> spans;
    ULONGLONG second = 0, quietUntil = 0;
    int changes = 0, overruns = 0;
};

struct LookState {
    winrt::com_ptr<IXamlDiagnostics> diag;
    winrt::com_ptr<IXamlDiagnosticsTestHooks> hooks;
    std::vector<std::unique_ptr<Bar>> bars;
    std::vector<winrt::weak_ref<FrameworkElement>> trays;
    std::vector<winrt::weak_ref<FrameworkElement>> flyouts;
    std::vector<winrt::weak_ref<FrameworkElement>> menuScrollers;
    std::vector<winrt::weak_ref<FrameworkElement>> jumpBorders;
    std::map<std::pair<void*, void*>, Written> written;
    unsigned pass = 0;
};

static HINSTANCE g_dll;
static bool g_isExplorer = true;
static HWND g_window;
static DWORD g_thread;
static LookState* g;
static BarSettings g_set;
static LiteLook g_look;
static bool g_applyPosted, g_platesPosted, g_stopped, g_off;
static HANDLE g_attaching, g_sited;
static volatile LONG g_inside, g_unloading;

// Explorer-only foreground hook for ShellExperienceHost jump lists (only installed when menuColor is on).
static HWINEVENTHOOK g_fgHook;
static DWORD g_shellPid;

enum { MSG_CHANGED = WM_APP + 10, MSG_PLATES, MSG_STOP, MSG_LEAVE };
enum { TIMER_RELEASE = 1, TIMER_RELOAD, TIMER_RETRY, TIMER_APPLY, TIMER_PLATES };

#define LOG(...) LogLine(__VA_ARGS__)

static const wchar_t* TapClassName()
{
    return g_isExplorer ? TAP_WINDOW_CLASS : SHELL_TAP_WINDOW_CLASS;
}

static void PostOnce(bool& posted, UINT msg)
{
    if (!posted && !g_stopped && g_window) posted = PostMessageW(g_window, msg, 0, 0) != FALSE;
}

// ---- reversible property writes

template <typename T> static bool SameAs(const Value& a, const Value& b)
{
    const auto x = a.try_as<T>(), y = b.try_as<T>();
    return x && y && *x == *y;
}

static bool Same(const Value& a, const Value& b)
{
    if (a == b) return true;
    if (!a || !b) return false;
    return SameAs<double>(a, b) || SameAs<Thickness>(a, b) || SameAs<Point>(a, b) ||
           SameAs<Visibility>(a, b) || SameAs<FontWeight>(a, b);
}

static const Written* FindWritten(const DependencyObject& o, const DependencyProperty& p)
{
    const auto it = g->written.find({ winrt::get_abi(o), winrt::get_abi(p) });
    return it == g->written.end() ? nullptr : &it->second;
}

static Value Original(const DependencyObject& o, const DependencyProperty& p)
{
    const Value now = o.ReadLocalValue(p);
    const Written* w = FindWritten(o, p);
    return w && Same(now, w->ours) ? w->before : now;
}

static void Set(const DependencyObject& o, const DependencyProperty& p, const Value& value)
{
    const Value now = o.ReadLocalValue(p), before = Original(o, p);
    g->written.insert_or_assign({ winrt::get_abi(o), winrt::get_abi(p) }, Written{ o, p, before, value, g->pass });
    if (!Same(now, value)) o.SetValue(p, value);
}

static void RestoreOthers()
{
    for (auto it = g->written.begin(); it != g->written.end();) {
        if (it->second.pass == g->pass) { ++it; continue; }
        const Written w = it->second;
        it = g->written.erase(it);
        const DependencyObject obj = w.object.get();
        if (!obj) continue;
        try {
            if (!Same(obj.ReadLocalValue(w.property), w.ours)) continue;
            if (w.before == DependencyProperty::UnsetValue()) obj.ClearValue(w.property);
            else obj.SetValue(w.property, w.before);
        } catch (const winrt::hresult_error& e) {
            LOG(L"[tap] could not restore property: 0x%08X", (unsigned)e.code());
        }
    }
}

static void Reshape(const FrameworkElement& e, double scaleX, double scaleY, float originY, double moveY)
{
    if (scaleX == 1 && scaleY == 1 && !moveY) return;
    const Written* w = FindWritten(e, UIElement::RenderTransformProperty());
    CompositeTransform t = w ? w->ours.try_as<CompositeTransform>() : nullptr;
    if (!t || t.ScaleX() != scaleX || t.ScaleY() != scaleY || t.TranslateY() != moveY) {
        t = CompositeTransform();
        t.ScaleX(scaleX);
        t.ScaleY(scaleY);
        t.TranslateY(moveY);
    }
    Set(e, UIElement::RenderTransformOriginProperty(), winrt::box_value(Point{ .5f, originY }));
    Set(e, UIElement::RenderTransformProperty(), t);
}

// ---- taskbar plates

static winrt::Windows::UI::Color ToColor(unsigned argb)
{
    return { (BYTE)(argb >> 24), (BYTE)(argb >> 16), (BYTE)(argb >> 8), (BYTE)argb };
}

static void Paint(const Border& plate, const PlateFill& f, bool stroke)
{
    const Brush have = plate.Background();
    if (f.kind == PlateFill::ACRYLIC) {
        AcrylicBrush b = have.try_as<AcrylicBrush>();
        if (!b) {
            b = AcrylicBrush();
            b.BackgroundSource(AcrylicBackgroundSource::Backdrop);
        }
        b.TintColor(ToColor(0xFF000000 | f.m.tint));
        b.TintOpacity(f.m.tintOpacity);
        b.TintLuminosityOpacity((double)f.m.luminosity);
        b.FallbackColor(ToColor(0xFF000000 | f.m.solid));
        if (b != have) plate.Background(b);
    } else {
        SolidColorBrush b = have.try_as<SolidColorBrush>();
        if (!b) b = SolidColorBrush();
        b.Color(ToColor(f.kind == PlateFill::SOLID ? (((unsigned)f.alpha << 24) | f.m.solid) : 0));
        if (b != have) plate.Background(b);
    }
    SolidColorBrush line = plate.BorderBrush().try_as<SolidColorBrush>();
    if (!line) plate.BorderBrush(line = SolidColorBrush());
    line.Color(ToColor(g_look.panelStroke));
    const double t = stroke ? 1 : 0;
    plate.BorderThickness({ t, t, t, t });
}

static void SetPlateCount(Bar& b, size_t n)
{
    while (b.plates.size() > n) {
        const Border p = b.plates.back();
        b.plates.pop_back();
        uint32_t at = 0;
        if (const auto from = VisualTreeHelper::GetParent(p).try_as<Panel>(); from && from.Children().IndexOf(p, at))
            from.Children().RemoveAt(at);
    }
    while (b.plates.size() < n) {
        Border p;
        p.IsHitTestVisible(false);
        b.host.Children().InsertAt(0, p);
        b.plates.push_back(p);
    }
}

static std::vector<Span> MeasureIslands(const Bar& b)
{
    std::vector<Span> items;
    const auto add = [&](const FrameworkElement& e) {
        if (!e || e.Visibility() != Visibility::Visible) return;
        const Rect r = e.TransformToVisual(b.host).TransformBounds({ 0, 0, (float)e.ActualWidth(), (float)e.ActualHeight() });
        items.push_back({ r.X, r.X + r.Width });
    };
    for (int i = 0, n = VisualTreeHelper::GetChildrenCount(b.row); i < n; i++) {
        const auto child = VisualTreeHelper::GetChild(b.row, i).try_as<FrameworkElement>();
        if (child != b.trayHolder) add(child);
    }
    add(b.tray);
    return Islands(items, (float)b.host.ActualWidth());
}

static bool Floats(const Bar& b) { return g_set.shape != SHAPE_WINDOWS && b.inset > 0; }
static bool OwnBar(const Bar& b) { return Floats(b) || (g_set.material != MATERIAL_WINDOWS && !g_look.highContrast); }
static bool WantsIslands(const Bar& b) { return g_set.shape == SHAPE_ISLANDS && b.host && b.row && b.tray && b.inset > 0 && b.overruns < 3; }

static void PlacePlates(Bar& b)
{
    if (!b.host) { SetPlateCount(b, 0); return; }
    std::vector<Span> spans;
    const ULONGLONG now = GetTickCount64();
    if (WantsIslands(b) && now >= b.quietUntil) {
        spans = MeasureIslands(b);
        if (now - b.second > 1000) { b.second = now; b.changes = 0; }
        if (!SameSpans(spans, b.spans) && ++b.changes > 20) {
            LOG(L"[tap] islands changed >20 times/sec; cooling down");
            b.quietUntil = now + 2000;
            b.overruns++;
            spans.clear();
            SetTimer(g_window, TIMER_RETRY, 2100, nullptr);
        }
    }
    const bool floats = Floats(b);
    const PlateFill fill = PlateFillFor(g_set, g_look);
    const size_t need = !spans.empty() ? spans.size()
                      : (floats || (OwnBar(b) && fill.kind != PlateFill::NONE)) ? 1 : 0;
    SetPlateCount(b, need);
    for (size_t i = 0; i < b.plates.size(); i++) {
        const Border& p = b.plates[i];
        Paint(p, fill, floats);
        const double r = floats ? 8 : 0;
        p.CornerRadius({ r, r, r, r });
        if (!spans.empty()) {
            p.HorizontalAlignment(HorizontalAlignment::Left);
            p.Margin({ spans[i].left, b.inset, 0, b.inset });
            p.Width(spans[i].right - spans[i].left);
        } else {
            p.HorizontalAlignment(HorizontalAlignment::Stretch);
            p.Margin(floats ? Thickness{ kPlateSide, b.inset, kPlateSide, b.inset } : Thickness{});
            p.ClearValue(FrameworkElement::WidthProperty());
        }
    }
    b.spans = std::move(spans);
}

// ---- element lookup and styling

static FrameworkElement Find(const DependencyObject& from, std::wstring_view name)
{
    for (int i = 0, n = VisualTreeHelper::GetChildrenCount(from); i < n; i++) {
        const DependencyObject child = VisualTreeHelper::GetChild(from, i);
        const auto e = child.try_as<FrameworkElement>();
        if (e && e.Name() == name) return e;
        if (const auto deeper = Find(child, name)) return deeper;
    }
    return nullptr;
}

static DependencyObject Top(DependencyObject o)
{
    while (const auto up = VisualTreeHelper::GetParent(o)) o = up;
    return o;
}

static UIElement ChildAbove(const DependencyObject& e, const DependencyObject& of)
{
    for (DependencyObject o = e, up{ nullptr }; o; o = up)
        if ((up = VisualTreeHelper::GetParent(o)) == of) return o.try_as<UIElement>();
    return nullptr;
}

enum Where { OUTSIDE, IN_ROW, IN_TRAY, SKIP };

static Where StyleElement(const FrameworkElement& e, std::wstring_view name, Bar* b, Where where)
{
    if (name == L"SystemTrayFrameGrid") {
        if (b) b->tray = e;
        if (b && where == IN_ROW) b->trayHolder = ChildAbove(e, b->row);
        return IN_TRAY;
    }
    if (where == OUTSIDE) {
        if (b && name == L"TaskbarFrameRepeater") {
            b->row = e;
            return IN_ROW;
        }
        if (b && !b->host && name == L"BackgroundControl") {
            const auto fill = Find(e, L"BackgroundFill"), line = Find(e, L"BackgroundStroke");
            if (fill) b->host = VisualTreeHelper::GetParent(fill).try_as<Panel>();
            if (b->host && OwnBar(*b)) Set(fill, UIElement::OpacityProperty(), winrt::box_value(0.));
            if (line && (Floats(*b) || g_set.removeSeparator))
                Set(line, UIElement::OpacityProperty(), winrt::box_value(0.));
            return SKIP;
        }
        return OUTSIDE;
    }

    const bool floats = b && Floats(*b);
    if (name == L"BackgroundElement" || name == L"MultiWindowElement" || name == L"SharedWindowElement" || name == L"BackgroundBorder") {
        const double full = floats ? b->height - 2 * b->inset : 0;
        if (floats && full > 4) Reshape(e, 1, (full - 4) / full, .5f, 0);
    } else if (name == L"RunningIndicator") {
        const double lift = floats ? -2 : 0;
        if (g_set.indicator == INDICATOR_WIDE) {
            Reshape(e, 1.5, 1, 1, lift);
            Set(e, Shapes::Rectangle::RadiusXProperty(), winrt::box_value(1.));
        } else if (g_set.indicator == INDICATOR_DOT) {
            Reshape(e, 2 / 3., 4 / 3., 1, lift);
            Set(e, Shapes::Rectangle::RadiusXProperty(), winrt::box_value(3.));
        } else {
            Reshape(e, 1, 1, 1, lift);
        }
    } else if (name == L"ProgressIndicator") {
        if (floats) Reshape(e, 1, 1, 1, -2);
    } else if (name == L"TimeInnerTextBlock" || name == L"DateInnerTextBlock") {
        if (g_set.semiboldClock) Set(e, TextBlock::FontWeightProperty(), winrt::box_value(FontWeight{ 600 }));
        if (g_set.timeOnly && name == L"DateInnerTextBlock")
            Set(e, UIElement::VisibilityProperty(), winrt::box_value(Visibility::Collapsed));
    }
    return where;
}

static void Walk(const DependencyObject& o, Bar* b, Where where)
{
    if (const auto e = o.try_as<FrameworkElement>()) {
        const winrt::hstring name = e.Name();
        if (!name.empty()) where = StyleElement(e, name, b, where);
        if (where == SKIP) return;
    }
    for (int i = 0, n = VisualTreeHelper::GetChildrenCount(o); i < n; i++)
        Walk(VisualTreeHelper::GetChild(o, i), b, where);
}

static void OnLayout(const Bar& b)
{
    if (g_platesPosted || g_stopped || !WantsIslands(b) || GetTickCount64() < b.quietUntil) return;
    g_platesPosted = true;
    SetTimer(g_window, TIMER_PLATES, 16, nullptr);
}

static bool StyleBar(Bar& b, std::vector<DependencyObject>& roots)
{
    const FrameworkElement frame = b.frame.get();
    const auto changed = [](auto&&...) { PostOnce(g_applyPosted, MSG_CHANGED); };
    const Panel host = b.host;
    b.host = nullptr; b.row = nullptr; b.tray = nullptr; b.trayHolder = nullptr;
    if (!frame.IsLoaded()) {
        SetPlateCount(b, 0);
        b.layout.revoke();
        if (!b.loaded) b.loaded = frame.Loaded(winrt::auto_revoke, changed);
        return false;
    }
    if (!b.sized) {
        b.unloaded = frame.Unloaded(winrt::auto_revoke, changed);
        b.sized = frame.SizeChanged(winrt::auto_revoke, changed);
    }
    b.height = frame.ActualHeight();
    b.inset = b.height > frame.ActualWidth() ? 0 : b.height < 40 ? 2 : kPlateTop;
    roots.push_back(Top(frame));
    Walk(roots.back(), &b, OUTSIDE);
    if (b.host != host) SetPlateCount(b, 0);

    if (Floats(b) && b.row) {
        auto m = winrt::unbox_value_or<Thickness>(Original(b.row, FrameworkElement::MarginProperty()), {});
        m.Left += 10;
        if (!b.trayHolder) m.Right += 10;
        Set(b.row, FrameworkElement::MarginProperty(), winrt::box_value(m));
    }
    PlacePlates(b);
    if (!WantsIslands(b)) b.layout.revoke();
    else if (!b.layout) b.layout = frame.LayoutUpdated(winrt::auto_revoke, [p = &b](auto&&...) {
        try { OnLayout(*p); } catch (...) {}
    });
    return true;
}

static void StylePreview(const FrameworkElement& flyout)
{
    if (g_set.previewMode == PREVIEW_WINDOWS || g_look.highContrast) return;
    const auto surface = Find(flyout, L"HoverFlyoutBackground").try_as<Border>();
    const auto fill = surface ? Find(surface, L"BackgroundFill") : nullptr;
    if (!fill) return;
    if (g_set.previewMode == PREVIEW_COLOR) {
        const auto color = ToColor(((unsigned)(g_set.previewOpacity * 255 / 100) << 24) | (g_set.previewColor & 0xFFFFFF));
        const Written* w = FindWritten(surface, Border::BackgroundProperty());
        SolidColorBrush b = w ? w->ours.try_as<SolidColorBrush>() : nullptr;
        if (!b || b.Color() != color) b = SolidColorBrush(color);
        Set(surface, Border::BackgroundProperty(), b);
    }
    Set(fill, UIElement::OpacityProperty(), winrt::box_value(0.));
}

static void StyleMenuBorder(const Border& border)
{
    if (!g_set.menuColor || g_look.highContrast || !border) return;
    const auto color = ToColor(((unsigned)(g_set.menuOpacity * 255 / 100) << 24) | (g_set.menuRgb & 0xFFFFFF));
    const Written* w = FindWritten(border, Border::BackgroundProperty());
    SolidColorBrush b = w ? w->ours.try_as<SolidColorBrush>() : nullptr;
    if (!b || b.Color() != color) b = SolidColorBrush(color);
    Set(border, Border::BackgroundProperty(), b);
}

static void StyleMenuScroller(const FrameworkElement& scroller)
{
    if (!g_set.menuColor || g_look.highContrast) return;
    if (const auto border = VisualTreeHelper::GetParent(scroller).try_as<Border>())
        StyleMenuBorder(border);
}

static void StyleJumpBorder(const FrameworkElement& el)
{
    if (const auto border = el.try_as<Border>())
        StyleMenuBorder(border);
}

// ---- taskbar window surface clearing (prevents stale white GDI pixels showing through clear/floating bars)

static void ClearSurface(HWND w)
{
    RECT r;
    const HDC dc = GetWindowRect(w, &r) ? GetDCEx(w, nullptr, DCX_WINDOW | DCX_CACHE) : nullptr;
    if (!dc) return;
    OffsetRect(&r, -r.left, -r.top);
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    ReleaseDC(w, dc);
}

static LRESULT CALLBACK SurfaceProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
{
    if (m == WM_PAINT) ClearSurface(w);
    if (m == WM_NCDESTROY) RemoveWindowSubclass(w, SurfaceProc, id);
    return DefSubclassProc(w, m, wp, lp);
}

static std::vector<HWND> Taskbars()
{
    std::vector<HWND> out;
    EnumThreadWindows(g_thread, [](HWND w, LPARAM lp) -> BOOL {
        wchar_t cls[64];
        if (GetClassNameW(w, cls, 64) && (!lstrcmpW(cls, TRAY_CLASS) || !lstrcmpW(cls, SECONDARY_TRAY_CLASS)))
            ((std::vector<HWND>*)lp)->push_back(w);
        return TRUE;
    }, (LPARAM)&out);
    return out;
}

static void SignalReady()
{
    if (!g_isExplorer) return;
    if (const HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, TAP_READY_EVENT)) {
        SetEvent(e);
        CloseHandle(e);
    }
}

// ---- ShellExperienceHost jump list hook (installed ONLY when menuColor is enabled)

extern "C" __declspec(dllexport) LRESULT CALLBACK TapHookProc(int code, WPARAM wp, LPARAM lp);

static bool IsShellExperienceHost(DWORD pid)
{
    if (pid == g_shellPid) return true;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(p, 0, path, &n) != FALSE;
    CloseHandle(p);
    if (!ok) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    if (name && _wcsicmp(name + 1, L"ShellExperienceHost.exe") == 0) {
        g_shellPid = pid;
        return true;
    }
    return false;
}

static void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG, DWORD, DWORD)
{
    if (!hwnd || idObject != OBJID_WINDOW || !g_set.menuColor || g_off || g_stopped) return;

    // Fast path: reject non-CoreWindow foreground switches on the stack before any OpenProcess call.
    wchar_t cls[40];
    if (!GetClassNameW(hwnd, cls, _countof(cls)) || lstrcmpW(cls, L"Windows.UI.Core.CoreWindow") != 0)
        return;

    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (!tid || !IsShellExperienceHost(pid)) return;

    // If ShellExperienceHost already hosts our TAP window, just post TAP_APPLY (no hook needed).
    if (const HWND shellTap = FindWindowW(SHELL_TAP_WINDOW_CLASS, nullptr)) {
        DWORD shellTapPid = 0;
        GetWindowThreadProcessId(shellTap, &shellTapPid);
        if (shellTapPid == pid) {
            PostMessageW(shellTap, TAP_APPLY, 0, 0);
            return;
        }
    }

    const HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, TapHookProc, g_dll, tid);
    if (!hook) {
        LOG(L"[tap] could not hook ShellExperienceHost (%lu)", GetLastError());
        return;
    }
    DWORD_PTR res = 0;
    SendMessageTimeoutW(hwnd, WM_NULL, TAP_PING, 0, SMTO_NORMAL | SMTO_ABORTIFHUNG, 1500, &res);
    UnhookWindowsHookEx(hook);
}

static void UpdateForegroundHook()
{
    if (!g_isExplorer) return;
    const bool want = g_set.menuColor && !g_off && !g_stopped;
    if (want && !g_fgHook) {
        g_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                   OnForeground, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (!g_fgHook) LOG(L"[tap] foreground hook failed (%lu)", GetLastError());
    } else if (!want && g_fgHook) {
        UnhookWinEvent(g_fgHook);
        g_fgHook = nullptr;
    }
    if (const HWND shellTap = FindWindowW(SHELL_TAP_WINDOW_CLASS, nullptr))
        PostMessageW(shellTap, g_off || g_stopped ? TAP_UNLOAD : TAP_APPLY, 0, 0);
}

// ---- apply & reload

static void Apply()
{
    g_applyPosted = false;
    g->pass++;

    const auto each = [](std::vector<winrt::weak_ref<FrameworkElement>>& list, auto&& style) {
        for (auto it = list.begin(); it != list.end();) {
            const FrameworkElement e = it->get();
            if (!e) { it = list.erase(it); continue; }
            try { style(e); } catch (const winrt::hresult_error&) {}
            ++it;
        }
    };

    if (!g_isExplorer) {
        each(g->jumpBorders, StyleJumpBorder);
        RestoreOthers();
        return;
    }

    std::vector<DependencyObject> roots;
    size_t styled = 0;
    for (auto it = g->bars.begin(); it != g->bars.end();) {
        if (!(*it)->frame.get()) { it = g->bars.erase(it); continue; }
        try {
            styled += StyleBar(**it, roots);
        } catch (const winrt::hresult_error& e) {
            LOG(L"[tap] taskbar style error: 0x%08X %s", (unsigned)e.code(), e.message().c_str());
        }
        ++it;
    }
    each(g->trays, [&](const FrameworkElement& tray) {
        const DependencyObject root = Top(tray);
        if (std::find(roots.begin(), roots.end(), root) == roots.end()) Walk(root, nullptr, OUTSIDE);
    });
    each(g->flyouts, StylePreview);
    each(g->menuScrollers, StyleMenuScroller);
    RestoreOthers();

    const std::vector<HWND> taskbars = Taskbars();
    const bool needsClear = !g_off && g_set.NeedsClearSurface();
    for (HWND w : taskbars) {
        DWORD_PTR data = 0;
        if (!needsClear) RemoveWindowSubclass(w, SurfaceProc, 1);
        else if (!GetWindowSubclass(w, SurfaceProc, 1, &data) && SetWindowSubclass(w, SurfaceProc, 1, 0))
            ClearSurface(w);
    }
    if (styled && styled >= taskbars.size()) SignalReady();
}

static void Reload()
{
    g_set = g_off ? BarSettings{} : LoadSettings();
    if (g_off) {
        g_set.material = MATERIAL_WINDOWS;
        g_set.shape = SHAPE_WINDOWS;
        g_set.removeSeparator = false;
        g_set.indicator = INDICATOR_WINDOWS;
        g_set.timeOnly = false;
        g_set.semiboldClock = false;
        g_set.previewMode = PREVIEW_WINDOWS;
        g_set.menuColor = false;
    }
    LiteLookLoad(&g_look);
    for (auto& b : g->bars) { b->overruns = 0; b->quietUntil = 0; }
    UpdateForegroundHook();
    Apply();
}

// ---- XAML diagnostics callbacks (may run on any XAML thread)

static thread_local HWND t_window;
static SRWLOCK g_windowsLock = SRWLOCK_INIT;
static std::vector<HWND>* g_windows;

static HWND MakeWindow(HWND parent)
{
    const HWND w = CreateWindowExW(0, TapClassName(), nullptr, WS_POPUP, 0, 0, 0, 0, parent, nullptr, g_dll, nullptr);
    if (!w) return nullptr;
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR) new std::vector<InstanceHandle>);
    AcquireSRWLockExclusive(&g_windowsLock);
    g_windows->push_back(w);
    ReleaseSRWLockExclusive(&g_windowsLock);
    return t_window = w;
}

static void ReleaseLater(InstanceHandle h)
{
    if (!h || !g || !g->hooks || (!t_window && !MakeWindow(HWND_MESSAGE))) return;
    ((std::vector<InstanceHandle>*)GetWindowLongPtrW(t_window, GWLP_USERDATA))->push_back(h);
    SetTimer(t_window, TIMER_RELEASE, 200, nullptr);
}

static void ReleaseNow(HWND w)
{
    KillTimer(w, TIMER_RELEASE);
    std::vector<InstanceHandle> list;
    list.swap(*(std::vector<InstanceHandle>*)GetWindowLongPtrW(w, GWLP_USERDATA));
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
    if (g && g->hooks)
        for (const InstanceHandle h : list) g->hooks->UnregisterInstance(h);
}

static bool IsType(const VisualElement& v, const wchar_t* type)
{
    return v.Type && !wcscmp(v.Type, type);
}

static void PushUnique(std::vector<winrt::weak_ref<FrameworkElement>>& list, const FrameworkElement& e)
{
    if (std::none_of(list.begin(), list.end(), [&](const auto& have) { return have.get() == e; }))
        list.push_back(e);
}

static void OnAdded(const VisualElement& v)
{
    if (!g_isExplorer) {
        if (!v.Name) return;
        const bool isJump = !wcscmp(v.Name, L"JumpListRestyledAcrylic") ||
                            !wcscmp(v.Name, L"JumpListAcrylic") ||
                            !wcscmp(v.Name, L"SystemItemsAcrylic");
        if (!isJump) return;
        Value o;
        if (SUCCEEDED(g->diag->GetIInspectableFromHandle(v.Handle, (::IInspectable**)winrt::put_abi(o)))) {
            if (const auto e = o.try_as<FrameworkElement>()) {
                PushUnique(g->jumpBorders, e);
                PostOnce(g_applyPosted, MSG_CHANGED);
            }
        }
        return;
    }

    static const wchar_t* const names[] = {
        L"BackgroundControl", L"BackgroundFill", L"BackgroundStroke", L"TaskbarFrameRepeater",
        L"SystemTrayFrameGrid", L"BackgroundElement", L"MultiWindowElement", L"SharedWindowElement",
        L"BackgroundBorder", L"RunningIndicator", L"ProgressIndicator", L"TimeInnerTextBlock",
        L"DateInnerTextBlock", L"HoverFlyoutBackground"
    };

    const bool frame = IsType(v, L"Taskbar.TaskbarFrame");
    const bool tray = IsType(v, L"SystemTray.SystemTrayFrame");
    const bool flyout = IsType(v, L"Taskbar.FlyoutFrame");
    const bool menuScroller = v.Name && !wcscmp(v.Name, L"MenuFlyoutPresenterScrollViewer");

    if (frame || tray || flyout || menuScroller) {
        Value o;
        winrt::check_hresult(g->diag->GetIInspectableFromHandle(v.Handle, (::IInspectable**)winrt::put_abi(o)));
        const auto e = o.as<FrameworkElement>();
        if (frame) {
            if (std::none_of(g->bars.begin(), g->bars.end(), [&](const auto& b) { return b->frame.get() == e; })) {
                g->bars.push_back(std::make_unique<Bar>());
                g->bars.back()->frame = e;
            }
        } else if (tray) {
            PushUnique(g->trays, e);
        } else if (flyout) {
            PushUnique(g->flyouts, e);
        } else if (menuScroller) {
            PushUnique(g->menuScrollers, e);
        }
    } else if (!v.Name || std::none_of(std::begin(names), std::end(names), [&](const wchar_t* n) { return !wcscmp(n, v.Name); })) {
        return;
    }
    PostOnce(g_applyPosted, MSG_CHANGED);
}

// {B8E4A2D3-7C5F-4F9B-8D32-6E9F8C3A5B74}
static const CLSID kTapClass = { 0xb8e4a2d3, 0x7c5f, 0x4f9b, { 0x8d, 0x32, 0x6e, 0x9f, 0x8c, 0x3a, 0x5b, 0x74 } };

static struct Tap final : IObjectWithSite, IVisualTreeServiceCallback2 {
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) *out = static_cast<IObjectWithSite*>(this);
        else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2)) *out = static_cast<IVisualTreeServiceCallback2*>(this);
        else return *out = nullptr, E_NOINTERFACE;
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP SetSite(IUnknown* site) override
    {
        if (!site || !g || g->diag) return S_OK;
        const HRESULT hr = site->QueryInterface(__uuidof(IXamlDiagnostics), g->diag.put_void());
        if (SUCCEEDED(hr)) site->QueryInterface(__uuidof(IXamlDiagnosticsTestHooks), g->hooks.put_void());
        FreeLibrary(g_dll);
        SetEvent(g_sited);
        return hr;
    }
    STDMETHODIMP GetSite(REFIID, void** out) override { return *out = nullptr, E_NOTIMPL; }

    STDMETHODIMP OnVisualTreeChange(ParentChildRelation relation, VisualElement v, VisualMutationType type) override
    {
        InterlockedIncrement(&g_inside);
        try {
            if (type == Add && GetCurrentThreadId() == g_thread) OnAdded(v);
        } catch (...) {}
        ReleaseLater(v.Handle);
        ReleaseLater(relation.Parent);
        SysFreeString(v.Name);
        SysFreeString(v.Type);
        SysFreeString(v.SrcInfo.FileName);
        SysFreeString(v.SrcInfo.Hash);
        InterlockedDecrement(&g_inside);
        return S_OK;
    }
    STDMETHODIMP OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) override { return S_OK; }
} g_tap;

static struct Factory final : IClassFactory {
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        const bool ok = riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory);
        *out = ok ? this : nullptr;
        return ok ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** out) override
    {
        *out = nullptr;
        return outer ? CLASS_E_NOAGGREGATION : g_tap.QueryInterface(riid, out);
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }
} g_factory;

// ---- attaching (with DisableCompositionDiag IAT hook)

static DWORD g_answering;

static LSTATUS WINAPI AnswerOpenKey(HKEY key, LPCWSTR name, DWORD options, REGSAM access, PHKEY out)
{
    const LSTATUS r = RegOpenKeyExW(key, name, options, access, out);
    if (r == ERROR_SUCCESS || GetCurrentThreadId() != g_answering || !name || _wcsicmp(name, L"Software\\Microsoft\\XAML\\Debug"))
        return r;
    return RegOpenKeyExW(key, L"Software\\Microsoft", options, access, out);
}

static LSTATUS WINAPI AnswerQueryValue(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size)
{
    if (GetCurrentThreadId() != g_answering || !name || _wcsicmp(name, L"DisableCompositionDiag"))
        return RegQueryValueExW(key, name, reserved, type, data, size);
    if (type) *type = REG_DWORD;
    const bool fits = !data || (size && *size >= sizeof(DWORD));
    if (data && fits) *(DWORD*)data = 1;
    if (size) *size = sizeof(DWORD);
    return fits ? ERROR_SUCCESS : ERROR_MORE_DATA;
}

static void** ImportSlot(HMODULE module, const char* name)
{
    BYTE* base = (BYTE*)module;
    const auto nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.Size) return nullptr;
    for (auto d = (const IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; d++) {
        auto names = (const IMAGE_THUNK_DATA*)(base + d->OriginalFirstThunk);
        auto slots = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++)
            if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) &&
                !strcmp(((const IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData))->Name, name))
                return (void**)&slots->u1.Function;
    }
    return nullptr;
}

static void* Swap(void** slot, void* with)
{
    DWORD protect;
    if (!slot || !with || !VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protect)) return nullptr;
    void* const had = InterlockedExchangePointer(slot, with);
    VirtualProtect(slot, sizeof(void*), protect, &protect);
    return had;
}

static HRESULT Attach()
{
    wchar_t self[MAX_PATH];
    const DWORD n = GetModuleFileNameW(g_dll, self, MAX_PATH);
    if (!n || n >= MAX_PATH) return E_FAIL;
    const HMODULE xaml = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto initialize = xaml ? (decltype(&InitializeXamlDiagnosticsEx))GetProcAddress(xaml, "InitializeXamlDiagnosticsEx") : nullptr;
    if (!initialize) return E_NOINTERFACE;

    HRESULT hr = E_FAIL;
    for (int i = 1; i <= 500; i++) {
        wchar_t name[40];
        swprintf_s(name, L"VisualDiagConnection%d", i);
        hr = initialize(name, GetCurrentProcessId(), L"", self, kTapClass, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) break;
    }
    if (FAILED(hr)) return hr;
    if (WaitForSingleObject(g_sited, 5000) != WAIT_OBJECT_0 || !g->diag) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);

    const auto service = g->diag.try_as<IVisualTreeService3>();
    if (!service || !g->hooks) {
        if (!g->hooks) LOG(L"[tap] IXamlDiagnosticsTestHooks unavailable: refusing to attach to prevent XAML RAM leaks");
        return E_NOINTERFACE;
    }

    void **open = ImportSlot(xaml, "RegOpenKeyExW"), **query = ImportSlot(xaml, "RegQueryValueExW");
    g_answering = GetCurrentThreadId();
    void *const realOpen = Swap(open, (void*)AnswerOpenKey), *const realQuery = Swap(query, (void*)AnswerQueryValue);
    hr = service->AdviseVisualTreeChange(&g_tap);
    Swap(query, realQuery);
    Swap(open, realOpen);
    g_answering = 0;
    return hr;
}

static DWORD WINAPI AttachThread(void*)
{
    const HRESULT hr = Attach();
    if (FAILED(hr)) {
        LOG(L"[tap] attach failed in %s: 0x%08X", g_isExplorer ? L"explorer" : L"ShellExperienceHost", (unsigned)hr);
        PostMessageW(g_window, TAP_UNLOAD, 0, 0);
    } else if (g_isExplorer) {
        PostMessageW(g_window, TAP_APPLY, 0, 0);
    }
    return 0;
}

// ---- unloading

static void TurnOff()
{
    g_off = true;
    Reload();
}

static void Stop()
{
    TurnOff();
    g_stopped = true;
    if (g_fgHook) { UnhookWinEvent(g_fgHook); g_fgHook = nullptr; }
    g->bars.clear();
    if (g->diag)
        if (const auto service = g->diag.try_as<IVisualTreeService3>())
            service->UnadviseVisualTreeChange(&g_tap);
}

static DWORD WINAPI UnloadThread(void*)
{
    if (WaitForSingleObject(g_attaching, 10000) != WAIT_OBJECT_0) {
        LOG(L"[tap] attach still running: staying loaded until host restarts");
        g_unloading = 0;
        return 0;
    }
    const HANDLE stopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopped || !PostMessageW(g_window, MSG_STOP, (WPARAM)stopped, 0) ||
        WaitForSingleObject(stopped, 30000) != WAIT_OBJECT_0) {
        if (stopped) CloseHandle(stopped);
        return 0;
    }
    CloseHandle(stopped);
    for (int i = 0; g_inside && i < 500; i++) Sleep(10);

    AcquireSRWLockExclusive(&g_windowsLock);
    const std::vector<HWND> windows(g_windows->rbegin(), g_windows->rend());
    ReleaseSRWLockExclusive(&g_windowsLock);

    bool out = !g_inside;
    for (const HWND w : windows) {
        DWORD_PTR r = 0;
        if (IsWindow(w) && !SendMessageTimeoutW(w, MSG_LEAVE, 0, 0, SMTO_NORMAL, 10000, &r) && IsWindow(w))
            out = false;
    }
    if (!out) return 0;

    UnregisterClassW(TapClassName(), g_dll);
    delete g_windows;
    g_windows = nullptr;
    CloseHandle(g_attaching);
    CloseHandle(g_sited);
    FreeLibraryAndExitThread(g_dll, 0);
}

static LRESULT Handle(HWND w, UINT m, WPARAM wp)
{
    const bool live = !g_stopped;
    switch (m) {
    case WM_TIMER:
        if (wp == TIMER_RELEASE) { ReleaseNow(w); return 0; }
        KillTimer(w, wp);
        if (wp == TIMER_RELOAD && live) Reload();
        if (wp == TIMER_RETRY && live) Apply();
        if (wp == TIMER_APPLY && live) Apply();
        if (wp == TIMER_PLATES) {
            g_platesPosted = false;
            if (live) for (auto& b : g->bars) PlacePlates(*b);
        }
        return 0;
    case TAP_APPLY:
        g_off = false;
        if (live) { Reload(); SignalReady(); }
        return 0;
    case TAP_UNLOAD:
        if (w != g_window) return 0;
        if (live) TurnOff();
        if (!InterlockedExchange(&g_unloading, 1))
            if (const HANDLE t = CreateThread(nullptr, 0, UnloadThread, nullptr, 0, nullptr)) CloseHandle(t);
        return 0;
    case MSG_CHANGED:
        if (live) SetTimer(w, TIMER_APPLY, 16, nullptr);
        return 0;
    case MSG_PLATES:
        g_platesPosted = false;
        if (live) for (auto& b : g->bars) PlacePlates(*b);
        return 0;
    case MSG_STOP:
        Stop();
        return 0;
    case MSG_LEAVE:
        if (g && g->hooks) ReleaseNow(w);
        if (w == g_window) {
            delete g;
            g = nullptr;
            winrt::clear_factory_cache();
            g_window = nullptr;
        }
        DestroyWindow(w);
        return 0;
    }
    return 0;
}

static LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_TIMER || m >= WM_APP) {
        try {
            Handle(w, m, wp);
        } catch (const winrt::hresult_error& e) {
            LOG(L"[tap] message %u failed: 0x%08X %s", m, (unsigned)e.code(), e.message().c_str());
        } catch (...) {}
        if (m == MSG_STOP) SetEvent((HANDLE)wp);
        return 0;
    }
    if (m == WM_NCDESTROY) {
        delete (std::vector<InstanceHandle>*)SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        t_window = nullptr;
    }
    if (w == g_window && g_isExplorer && LiteLookChanged(m, wp, lp))
        SetTimer(w, TIMER_RELOAD, 100, nullptr);
    return DefWindowProcW(w, m, wp, lp);
}

static void Start()
{
    if (g_window) {
        PostMessageW(g_window, TAP_APPLY, 0, 0);
        return;
    }
    WNDCLASSW c = {};
    c.lpfnWndProc = WndProc;
    c.hInstance = g_dll;
    c.lpszClassName = TapClassName();
    HMODULE pinned = nullptr;
    if (!RegisterClassW(&c) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&g_factory, &pinned))
        return;
    g_thread = GetCurrentThreadId();
    g = new LookState;
    g_windows = new std::vector<HWND>;
    g_set = LoadSettings();
    LiteLookLoad(&g_look);
    g_sited = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_window = MakeWindow(nullptr);
    g_attaching = g_window ? CreateThread(nullptr, 0, AttachThread, nullptr, 0, nullptr) : nullptr;
    if (!g_attaching) LOG(L"[tap] could not start attach thread (%lu)", GetLastError());
}

extern "C" __declspec(dllexport) LRESULT CALLBACK TapHookProc(int code, WPARAM wp, LPARAM lp)
{
    const auto msg = (const CWPSTRUCT*)lp;
    if (code >= 0 && msg && msg->message == WM_NULL && msg->wParam == TAP_PING) Start();
    return CallNextHookEx(nullptr, code, wp, lp);
}

#pragma comment(linker, "/EXPORT:DllGetClassObject,PRIVATE")
extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out)
{
    return clsid == kTapClass ? g_factory.QueryInterface(riid, out) : CLASS_E_CLASSNOTAVAILABLE;
}

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_dll = dll;
        wchar_t exe[MAX_PATH];
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
            const wchar_t* name = wcsrchr(exe, L'\\');
            g_isExplorer = name && _wcsicmp(name + 1, L"explorer.exe") == 0;
        }
    }
    return TRUE;
}
