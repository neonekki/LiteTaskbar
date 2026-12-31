// LiteTaskbarSetup.exe - WinUI 3 setup window with live preview.
// Reads/writes HKCU\Software\LiteTaskbar via ../settings.h and invokes LiteTaskbar.exe.

#include "pch.h"
#include "MainWindow.xaml.h"
#include "settings.h"

#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif
#if __has_include("MainWindow.xaml.g.hpp")
#include "MainWindow.xaml.g.hpp"
#endif

using namespace winrt;
using namespace Microsoft::UI;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;

namespace winrt::LiteTaskbarSetup::implementation
{
    namespace
    {
        const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
        const wchar_t* kRunValue = L"LiteTaskbar";
        const wchar_t* kLegacyRun1 = L"TaskbarLite";
        const wchar_t* kLegacyRun2 = L"ClearTaskbar";
        const wchar_t* kReadyEventName = L"Local\\LiteTaskbarSetupReady";

        void Log(const char* fmt, ...)
        {
            char buf[600];
            va_list a;
            va_start(a, fmt);
            vsnprintf(buf, sizeof(buf), fmt, a);
            va_end(a);

            wchar_t path[MAX_PATH];
            if (!GetTempPathW(MAX_PATH, path)) return;
            if (wcscat_s(path, MAX_PATH, L"LiteTaskbarSetup.log") != 0) return;
            HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            DWORD w = 0;
            WriteFile(f, buf, (DWORD)lstrlenA(buf), &w, nullptr);
            WriteFile(f, "\r\n", 2, &w, nullptr);
            CloseHandle(f);
        }

        bool RunValueExists(const wchar_t* name)
        {
            wchar_t value[MAX_PATH + 32] = {};
            DWORD size = sizeof(value), type = 0;
            return RegGetValueW(HKEY_CURRENT_USER, kRunKey, name, RRF_RT_REG_SZ, &type, value, &size) == ERROR_SUCCESS;
        }

        std::wstring ModuleDir()
        {
            wchar_t path[MAX_PATH] = {};
            const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
            std::wstring dir(path, n);
            const size_t slash = dir.find_last_of(L'\\');
            if (slash != std::wstring::npos) dir.resize(slash + 1);
            return dir;
        }

        std::wstring FindEngineExe()
        {
            const std::wstring local = ModuleDir() + L"LiteTaskbar.exe";
            if (GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES) return local;
            const std::wstring dev = ModuleDir() + L"..\\..\\..\\LiteTaskbar.exe";
            if (GetFileAttributesW(dev.c_str()) != INVALID_FILE_ATTRIBUTES) return dev;
            return local;
        }

        bool RunAtLogin()
        {
            return RunValueExists(kRunValue) || RunValueExists(kLegacyRun1) || RunValueExists(kLegacyRun2);
        }

        bool SetRunAtLogin(bool on, DWORD mode)
        {
            if (!on) {
                const LONG rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
                RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun1);
                RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun2);
                return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
            }
            const wchar_t* suffix = mode == MODE_FULL ? L" --background" : L" --startup";
            const std::wstring command = L"\"" + FindEngineExe() + L"\"" + suffix;
            HKEY key = nullptr;
            if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
                return false;
            const LONG rc = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                                           reinterpret_cast<const BYTE*>(command.c_str()),
                                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
            if (rc != ERROR_SUCCESS) return false;
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun1);
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRun2);
            return true;
        }

        void RunEngine(const wchar_t* args)
        {
            const std::wstring exe = FindEngineExe();
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            std::wstring cmdline = L"\"" + exe + L"\" " + args;
            if (CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                               nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            } else {
                Log("LiteTaskbar.exe did not start (%lu)", GetLastError());
            }
        }

        DWORD RgbOf(Windows::UI::Color const& c)
        {
            return (static_cast<DWORD>(c.R) << 16) | (static_cast<DWORD>(c.G) << 8) | c.B;
        }

        Windows::UI::Color ColorOf(DWORD rgb, BYTE alpha)
        {
            Windows::UI::Color c;
            c.A = alpha;
            c.R = static_cast<uint8_t>((rgb >> 16) & 0xFF);
            c.G = static_cast<uint8_t>((rgb >> 8) & 0xFF);
            c.B = static_cast<uint8_t>(rgb & 0xFF);
            return c;
        }

        SolidColorBrush BrushOf(DWORD rgb, BYTE alpha)
        {
            SolidColorBrush brush;
            brush.Color(ColorOf(rgb, alpha));
            return brush;
        }

        std::wstring HexOf(DWORD rgb)
        {
            wchar_t text[8];
            swprintf_s(text, L"#%06X", static_cast<unsigned>(rgb & 0xFFFFFF));
            return text;
        }
    }

    MainWindow::MainWindow()
    {
        Log("---- setup start");
        InitializeComponent();

        try {
            ExtendsContentIntoTitleBar(true);
            SetTitleBar(TitleBarArea());
        } catch (...) {}

        try {
            if (auto tb = AppWindow().TitleBar()) {
                tb.PreferredTheme(Microsoft::UI::Windowing::TitleBarTheme::Dark);
                const auto transparent = Microsoft::UI::Colors::Transparent();
                tb.ButtonBackgroundColor(transparent);
                tb.ButtonInactiveBackgroundColor(transparent);
            }
        } catch (...) {}

        try { SystemBackdrop(MicaBackdrop{}); } catch (...) {}

        try {
            const double scale = GetDpiForSystem() / 96.0;
            this->AppWindow().Resize({ static_cast<int32_t>(1080 * scale), static_cast<int32_t>(800 * scale) });
        } catch (...) {}

        // Load the user's real desktop wallpaper into the live preview (falls back to gradient).
        try {
            wchar_t wall[MAX_PATH] = {};
            if (!ExpandEnvironmentStringsW(L"%APPDATA%\\Microsoft\\Windows\\Themes\\TranscodedWallpaper", wall, MAX_PATH) ||
                GetFileAttributesW(wall) == INVALID_FILE_ATTRIBUTES) {
                SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wall, 0);
            }
            if (wall[0] && GetFileAttributesW(wall) != INVALID_FILE_ATTRIBUTES) {
                Media::Imaging::BitmapImage img;
                img.DecodePixelWidth(640);
                img.UriSource(Windows::Foundation::Uri(wall));
                PreviewWallpaper().Source(img);
            }
        } catch (...) {}

        const BarSettings s = LoadSettings();

        ShapeWindows().IsChecked(s.shape == SHAPE_WINDOWS);
        ShapeFloating().IsChecked(s.shape == SHAPE_FLOATING);
        ShapeIslands().IsChecked(s.shape == SHAPE_ISLANDS);

        MaterialCombo().SelectedIndex(s.material <= MATERIAL_SOLID ? static_cast<int32_t>(s.material) : MATERIAL_CLEAR);
        TintAccentToggle().IsOn(s.tintAccent);
        TintColourPicker().Color(ColorOf(s.tintColor, 255));
        TintStrength().Value(s.tintStrength);

        TaskbarColourPicker().Color(ColorOf(s.taskbarColor, 255));
        Opacity().Value(s.taskbarOpacity);
        Separator().IsOn(s.removeSeparator);

        IndicatorWindows().IsChecked(s.indicator == INDICATOR_WINDOWS);
        IndicatorWide().IsChecked(s.indicator == INDICATOR_WIDE);
        IndicatorDot().IsChecked(s.indicator == INDICATOR_DOT);
        TimeOnlyToggle().IsOn(s.timeOnly);
        SemiboldClockToggle().IsOn(s.semiboldClock);

        PreviewClear().IsChecked(s.previewMode == PREVIEW_CLEAR);
        PreviewGray().IsChecked(s.previewMode == PREVIEW_WINDOWS);
        PreviewColourOption().IsChecked(s.previewMode == PREVIEW_COLOR);
        PreviewColourPicker().Color(ColorOf(s.previewColor, 255));
        PreviewOpacity().Value(s.previewOpacity);

        MenuDefault().IsChecked(!s.menuColor);
        MenuColourOption().IsChecked(s.menuColor);
        MenuColourPicker().Color(ColorOf(s.menuRgb, 255));
        MenuOpacity().Value(s.menuOpacity);

        ModeLite().IsChecked(s.runMode != MODE_FULL);
        ModeFull().IsChecked(s.runMode == MODE_FULL);
        Startup().IsOn(RunAtLogin());

        UpdateVisibility();
        UpdateSwatches();
        UpdateLabels();
        UpdatePreview();
        UpdateFooter();
        m_loading = false;

        if (HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, kReadyEventName)) {
            SetEvent(ready);
            CloseHandle(ready);
        }
    }

    void MainWindow::UpdateVisibility()
    {
        if (!MaterialCombo()) return;
        const int mat = MaterialCombo().SelectedIndex();
        TintBox().Visibility(mat == MATERIAL_TINTED ? Visibility::Visible : Visibility::Collapsed);
        TintColourRow().Visibility(!TintAccentToggle().IsOn() ? Visibility::Visible : Visibility::Collapsed);
        ColourBox().Visibility(mat == MATERIAL_SOLID ? Visibility::Visible : Visibility::Collapsed);
        Separator().Visibility(ShapeWindows().IsChecked().GetBoolean() ? Visibility::Visible : Visibility::Collapsed);
        PreviewColourBox().Visibility(PreviewColourOption().IsChecked().GetBoolean() ? Visibility::Visible : Visibility::Collapsed);
        MenuColourBox().Visibility(MenuColourOption().IsChecked().GetBoolean() ? Visibility::Visible : Visibility::Collapsed);
    }

    void MainWindow::UpdateSwatches()
    {
        if (!TaskbarSwatch()) return;

        const DWORD tint = RgbOf(TintColourPicker().Color());
        TintSwatch().Background(BrushOf(tint, 255));
        TintHex().Text(HexOf(tint));

        const DWORD taskbar = RgbOf(TaskbarColourPicker().Color());
        TaskbarSwatch().Background(BrushOf(taskbar, 255));
        TaskbarHex().Text(HexOf(taskbar));

        const DWORD preview = RgbOf(PreviewColourPicker().Color());
        PreviewSwatch().Background(BrushOf(preview, 255));
        PreviewHex().Text(HexOf(preview));

        const DWORD menu = RgbOf(MenuColourPicker().Color());
        MenuSwatch().Background(BrushOf(menu, 255));
        MenuHex().Text(HexOf(menu));
    }

    void MainWindow::UpdateLabels()
    {
        if (!OpacityValue()) return;
        TintStrengthValue().Text(std::to_wstring(static_cast<int>(TintStrength().Value() + 0.5)) + L"%");
        OpacityValue().Text(std::to_wstring(static_cast<int>(Opacity().Value() + 0.5)) + L"%");
        PreviewOpacityValue().Text(std::to_wstring(static_cast<int>(PreviewOpacity().Value() + 0.5)) + L"%");
        MenuOpacityValue().Text(std::to_wstring(static_cast<int>(MenuOpacity().Value() + 0.5)) + L"%");
    }

    void MainWindow::UpdatePreview()
    {
        if (!PreviewPopup()) return;

        const int mat = MaterialCombo().SelectedIndex();
        const bool isFloating = ShapeFloating().IsChecked().GetBoolean();
        const bool isIslands = ShapeIslands().IsChecked().GetBoolean();

        Brush barBrush{ nullptr };
        if (mat == MATERIAL_WINDOWS) {
            barBrush = BrushOf(0x202020, 210);
        } else if (mat == MATERIAL_ACRYLIC) {
            barBrush = BrushOf(0x202020, 155);
        } else if (mat == MATERIAL_TINTED) {
            const DWORD rgb = TintAccentToggle().IsOn() ? 0x0078D4 : RgbOf(TintColourPicker().Color());
            const BYTE a = static_cast<BYTE>(90 + TintStrength().Value() * 1.4);
            barBrush = BrushOf(rgb, a);
        } else if (mat == MATERIAL_SOLID) {
            const BYTE a = static_cast<BYTE>(Opacity().Value() * 255.0 / 100.0 + 0.5);
            if (a > 0) barBrush = BrushOf(RgbOf(TaskbarColourPicker().Color()), a);
        }

        if (isIslands) {
            PreviewTaskbar().Visibility(Visibility::Collapsed);
            PreviewIslandApps().Visibility(Visibility::Visible);
            PreviewIslandTray().Visibility(Visibility::Visible);
            PreviewIslandApps().Background(barBrush);
            PreviewIslandTray().Background(barBrush);
        } else {
            PreviewTaskbar().Visibility(Visibility::Visible);
            PreviewIslandApps().Visibility(Visibility::Collapsed);
            PreviewIslandTray().Visibility(Visibility::Collapsed);
            PreviewTaskbar().Background(barBrush);
            if (isFloating) {
                PreviewTaskbar().CornerRadius({ 8, 8, 8, 8 });
                PreviewTaskbar().Margin({ 8, 4, 8, 4 });
                PreviewTaskbar().BorderThickness({ 1, 1, 1, 1 });
                PreviewTaskbar().BorderBrush(BrushOf(0x757575, 102));
                PreviewSeparator().Visibility(Visibility::Collapsed);
            } else {
                PreviewTaskbar().CornerRadius({ 0, 0, 0, 0 });
                PreviewTaskbar().Margin({ 0, 0, 0, 0 });
                PreviewTaskbar().BorderThickness({ 0, 0, 0, 0 });
                PreviewSeparator().Visibility(Separator().IsOn() ? Visibility::Collapsed : Visibility::Visible);
            }
        }

        // Indicator preview
        if (IndicatorWide().IsChecked().GetBoolean()) {
            PreviewIndicator().Width(18);
            PreviewIndicator().Height(3);
            PreviewIndicator().CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
        } else if (IndicatorDot().IsChecked().GetBoolean()) {
            PreviewIndicator().Width(5);
            PreviewIndicator().Height(5);
            PreviewIndicator().CornerRadius({ 2.5, 2.5, 2.5, 2.5 });
        } else {
            PreviewIndicator().Width(12);
            PreviewIndicator().Height(3);
            PreviewIndicator().CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
        }

        // Clock preview
        const auto fw = SemiboldClockToggle().IsOn() ? Windows::UI::Text::FontWeight{ 600 } : Windows::UI::Text::FontWeight{ 400 };
        PreviewTime().FontWeight(fw);
        PreviewDate().FontWeight(fw);
        PreviewDate().Visibility(TimeOnlyToggle().IsOn() ? Visibility::Collapsed : Visibility::Visible);

        // Hover popup
        const bool clear = PreviewClear().IsChecked().GetBoolean();
        const bool gray = PreviewGray().IsChecked().GetBoolean();
        DWORD rgb = 0x2B2B2B;
        BYTE alpha = 0;
        std::wstring label = L"Clear (see-through)";
        if (gray) {
            alpha = 170;
            label = L"Windows default";
        } else if (!clear) {
            rgb = RgbOf(PreviewColourPicker().Color());
            alpha = static_cast<BYTE>(PreviewOpacity().Value() * 255.0 / 100.0 + 0.5);
            label = HexOf(rgb) + L"  ·  " + std::to_wstring(static_cast<int>(PreviewOpacity().Value() + 0.5)) + L"%";
        }
        PreviewPopup().Background(alpha ? BrushOf(rgb, alpha) : Brush{ nullptr });
        PreviewModeText().Text(label);

        // Right-click menu
        if (MenuColourOption().IsChecked().GetBoolean()) {
            const BYTE menuAlpha = static_cast<BYTE>(MenuOpacity().Value() * 255.0 / 100.0 + 0.5);
            PreviewMenu().Background(menuAlpha ? BrushOf(RgbOf(MenuColourPicker().Color()), menuAlpha) : Brush{ nullptr });
        } else {
            PreviewMenu().Background(BrushOf(0x2C2C2C, 235));
        }
    }

    void MainWindow::UpdateFooter()
    {
        if (!FooterNote()) return;
        FooterNote().Text(ModeFull().IsChecked().GetBoolean()
                              ? L"Full mode: one minimal tray app keeps the look applied."
                              : L"Lite mode: zero background processes.");
    }

    void MainWindow::OnShapeChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdateVisibility();
        UpdatePreview();
    }

    void MainWindow::OnMaterialChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateVisibility();
        UpdatePreview();
    }

    void MainWindow::OnTintAccentToggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdateVisibility();
        UpdatePreview();
    }

    void MainWindow::OnTintColourChanged(IInspectable const&, ColorChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateSwatches();
        UpdatePreview();
    }

    void MainWindow::OnTintStrengthChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateLabels();
        UpdatePreview();
    }

    void MainWindow::OnTaskbarColourChanged(IInspectable const&, ColorChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateSwatches();
        UpdatePreview();
    }

    void MainWindow::OnOpacityChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateLabels();
        UpdatePreview();
    }

    void MainWindow::OnSeparatorToggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdatePreview();
    }

    void MainWindow::OnIndicatorChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdatePreview();
    }

    void MainWindow::OnClockChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdatePreview();
    }

    void MainWindow::OnPreviewModeChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdateVisibility();
        UpdatePreview();
    }

    void MainWindow::OnPreviewColourChanged(IInspectable const&, ColorChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateSwatches();
        UpdatePreview();
    }

    void MainWindow::OnPreviewOpacityChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateLabels();
        UpdatePreview();
    }

    void MainWindow::OnMenuModeChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdateVisibility();
        UpdatePreview();
    }

    void MainWindow::OnMenuColourChanged(IInspectable const&, ColorChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateSwatches();
        UpdatePreview();
    }

    void MainWindow::OnMenuOpacityChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
    {
        if (m_loading) return;
        UpdateLabels();
        UpdatePreview();
    }

    void MainWindow::OnModeChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        UpdateFooter();
    }

    void MainWindow::OnStartupToggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (!Startup() || m_loading) return;
        const bool on = Startup().IsOn();
        const DWORD mode = ModeFull().IsChecked().GetBoolean() ? MODE_FULL : MODE_LITE;
        SetRunAtLogin(on, mode);
    }

    void MainWindow::OnRestoreDefaults(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;
        BarSettings s;
        s.material = MATERIAL_WINDOWS;
        s.shape = SHAPE_WINDOWS;
        s.removeSeparator = false;
        s.indicator = INDICATOR_WINDOWS;
        s.timeOnly = false;
        s.semiboldClock = false;
        s.previewMode = PREVIEW_WINDOWS;
        s.menuColor = false;
        s.runMode = MODE_LITE;
        SaveSettings(s);
        SetRunAtLogin(false, MODE_LITE);
        RunEngine(L"--off");
        Close();
    }

    void MainWindow::OnApply(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_loading) return;

        BarSettings s;
        s.shape = ShapeFloating().IsChecked().GetBoolean() ? SHAPE_FLOATING
                : ShapeIslands().IsChecked().GetBoolean() ? SHAPE_ISLANDS : SHAPE_WINDOWS;
        const int mat = MaterialCombo().SelectedIndex();
        s.material = (mat >= 0 && mat <= MATERIAL_SOLID) ? static_cast<DWORD>(mat) : MATERIAL_CLEAR;
        s.tintAccent = TintAccentToggle().IsOn();
        s.tintColor = RgbOf(TintColourPicker().Color());
        s.tintStrength = static_cast<DWORD>(TintStrength().Value() + 0.5);
        s.taskbarColor = RgbOf(TaskbarColourPicker().Color());
        s.taskbarOpacity = static_cast<DWORD>(Opacity().Value() + 0.5);
        s.removeSeparator = Separator().IsOn();

        s.indicator = IndicatorWide().IsChecked().GetBoolean() ? INDICATOR_WIDE
                    : IndicatorDot().IsChecked().GetBoolean() ? INDICATOR_DOT : INDICATOR_WINDOWS;
        s.timeOnly = TimeOnlyToggle().IsOn();
        s.semiboldClock = SemiboldClockToggle().IsOn();

        s.previewMode = PreviewClear().IsChecked().GetBoolean() ? PREVIEW_CLEAR
                      : PreviewColourOption().IsChecked().GetBoolean() ? PREVIEW_COLOR : PREVIEW_WINDOWS;
        s.previewColor = RgbOf(PreviewColourPicker().Color());
        s.previewOpacity = static_cast<DWORD>(PreviewOpacity().Value() + 0.5);

        s.menuColor = MenuColourOption().IsChecked().GetBoolean();
        s.menuRgb = RgbOf(MenuColourPicker().Color());
        s.menuOpacity = static_cast<DWORD>(MenuOpacity().Value() + 0.5);

        s.runMode = ModeFull().IsChecked().GetBoolean() ? MODE_FULL : MODE_LITE;

        SaveSettings(s);
        SetRunAtLogin(Startup().IsOn(), s.runMode);
        RunEngine(L"--startup");
        Close();
    }

    void MainWindow::OnCancel(IInspectable const&, RoutedEventArgs const&)
    {
        Close();
    }
}
