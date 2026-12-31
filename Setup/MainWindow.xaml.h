#pragma once

#include "MainWindow.g.h"

namespace winrt::LiteTaskbarSetup::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();

        void OnShapeChanged(winrt::Windows::Foundation::IInspectable const&,
                            winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnMaterialChanged(winrt::Windows::Foundation::IInspectable const&,
                               winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnTintAccentToggled(winrt::Windows::Foundation::IInspectable const&,
                                 winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTintColourChanged(winrt::Windows::Foundation::IInspectable const&,
                                 winrt::Microsoft::UI::Xaml::Controls::ColorChangedEventArgs const&);
        void OnTintStrengthChanged(winrt::Windows::Foundation::IInspectable const&,
                                   winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnTaskbarColourChanged(winrt::Windows::Foundation::IInspectable const&,
                                    winrt::Microsoft::UI::Xaml::Controls::ColorChangedEventArgs const&);
        void OnOpacityChanged(winrt::Windows::Foundation::IInspectable const&,
                              winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnSeparatorToggled(winrt::Windows::Foundation::IInspectable const&,
                                winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnIndicatorChanged(winrt::Windows::Foundation::IInspectable const&,
                                winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnClockChanged(winrt::Windows::Foundation::IInspectable const&,
                            winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnPreviewModeChanged(winrt::Windows::Foundation::IInspectable const&,
                                  winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnPreviewColourChanged(winrt::Windows::Foundation::IInspectable const&,
                                    winrt::Microsoft::UI::Xaml::Controls::ColorChangedEventArgs const&);
        void OnPreviewOpacityChanged(winrt::Windows::Foundation::IInspectable const&,
                                     winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnMenuModeChanged(winrt::Windows::Foundation::IInspectable const&,
                               winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnMenuColourChanged(winrt::Windows::Foundation::IInspectable const&,
                                 winrt::Microsoft::UI::Xaml::Controls::ColorChangedEventArgs const&);
        void OnMenuOpacityChanged(winrt::Windows::Foundation::IInspectable const&,
                                  winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnModeChanged(winrt::Windows::Foundation::IInspectable const&,
                           winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnStartupToggled(winrt::Windows::Foundation::IInspectable const&,
                              winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnRestoreDefaults(winrt::Windows::Foundation::IInspectable const&,
                               winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnApply(winrt::Windows::Foundation::IInspectable const&,
                     winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnCancel(winrt::Windows::Foundation::IInspectable const&,
                      winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    private:
        bool m_loading = true;

        void UpdateVisibility();
        void UpdateSwatches();
        void UpdateLabels();
        void UpdatePreview();
        void UpdateFooter();
    };
}

namespace winrt::LiteTaskbarSetup::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
