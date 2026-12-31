# LiteTaskbar

A lightweight Windows 11 taskbar customizer with **zero background processes** in lite mode, built
for minimal CPU and RAM usage.

Formerly **TaskbarLite** (and **ClearTaskbar**). Existing settings and startup entries are migrated
automatically.

## Features

- **Taskbar shape:** Windows full-width, **Floating** dock (rounded corners with margin), or split
  **Islands** (pill plates around the app buttons and system tray).
- **Taskbar material:** Windows default, **Clear** (fully see-through), **Acrylic**, **Tinted
  acrylic** (Windows accent or custom colour with adjustable tint strength), or **Solid colour**
  with 0–100% opacity.
- **Top separator line:** remove or keep the 1 px separator line (both XAML stroke and DWM border).
- **Active app indicator:** Windows default, **Wide line**, or **Dot**.
- **Clock formatting:** show only the time (date stays in the tooltip) and optional **Semibold** clock.
- **Hover preview background:** Clear, Windows default, or a custom colour with opacity.
- **Right-click menus:** Windows default or custom colour with opacity for the taskbar menu, Start
  button (Win+X) menu, and app jump lists (Close window, End task).
- **Two run modes:**
  - **Lite mode (default):** applies once and exits immediately — **0 background processes**, 0% idle CPU.
  - **Full mode:** keeps one minimal tray app (working-set trimmed, event-driven `GetMessageW` loop)
    to automatically re-apply after Explorer restarts.

## Low-overhead architecture

- **No XAML memory leaks:** `LiteTaskbarTap.dll` releases every reported XAML diagnostics handle via
  `IXamlDiagnosticsTestHooks::UnregisterInstance` (batched per thread) and tracks modified elements
  with `winrt::weak_ref`, so closed buttons, flyouts, and menus are never pinned in RAM.
- **Composition diagnostics disabled:** temporarily sets `DisableCompositionDiag = 1` during
  `AdviseVisualTreeChange` so Windows does not turn on heavy composition diagnostics.
- **Zero polling / zero idle timers:** purely event-driven on visual-tree mutations and theme
  changes; `LayoutUpdated` is subscribed only in Islands mode and coalesced to ~60 Hz.
- **Conditional jump-list hook:** the foreground event hook for `ShellExperienceHost.exe` jump lists
  is installed **only** when right-click menu colouring is enabled, and rejects non-CoreWindow switches
  on the stack without opening process handles.
- **Cleanly reversible & unloadable:** setting everything back to Windows default (or running
  `LiteTaskbar.exe --off`) restores original XAML properties and unloads `LiteTaskbarTap.dll`.

## Command line

```
LiteTaskbar.exe                          open the setup window
LiteTaskbar.exe --apply                  apply the saved look without opening setup
LiteTaskbar.exe --off                    restore Windows' default look and unload the TAP
LiteTaskbar.exe --mode lite|full         choose run mode (default: lite)
LiteTaskbar.exe --shape windows|floating|islands
LiteTaskbar.exe --material windows|clear|acrylic|tinted|solid
LiteTaskbar.exe --tint accent|RRGGBB     tint colour for tinted acrylic
LiteTaskbar.exe --tint-strength 0-100    tint strength percent
LiteTaskbar.exe --taskbar clear|RRGGBB   shortcut for clear or solid colour
LiteTaskbar.exe --opacity 0-100          solid colour opacity
LiteTaskbar.exe --separator on|off       keep (on) or remove (off) top separator line
LiteTaskbar.exe --indicator windows|wide|dot
LiteTaskbar.exe --time-only on|off       hide date in taskbar clock
LiteTaskbar.exe --semibold-clock on|off  semibold clock text
LiteTaskbar.exe --preview clear|default|RRGGBB
LiteTaskbar.exe --preview-opacity 0-100
LiteTaskbar.exe --menu default|RRGGBB    right-click menus colour
LiteTaskbar.exe --menu-opacity 0-100     right-click menus opacity
LiteTaskbar.exe --install                apply, enable startup, confirm
LiteTaskbar.exe --uninstall              remove startup, stop tray app, restore default look
```

Settings live in `HKCU\Software\LiteTaskbar` (with automatic fallback to `Software\TaskbarLite` and
`Software\ClearTaskbar`). Logs are written to `%TEMP%\LiteTaskbar.log` and `%TEMP%\LiteTaskbarSetup.log`.

## Build

Requires Visual Studio 2022+ with the C++ x64 toolset and Windows App SDK build tools:

```bat
build.bat
msbuild Setup\LiteTaskbarSetup.vcxproj -restore -p:Configuration=Release -p:Platform=x64
```

Or build and package a self-contained zip in `dist\`:

```powershell
powershell -ExecutionPolicy Bypass -File pack.ps1 -Version 2.0.0
```

## License

GPLv3 - see [LICENSE](LICENSE).
