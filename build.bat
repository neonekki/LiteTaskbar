@echo off
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio installer not found.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the C++ toolset was not found.
    exit /b 1
)

call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

rc /nologo /fo LiteTaskbar.res LiteTaskbar.rc
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++20 /W4 /wd4100 /DUNICODE /D_UNICODE /O1 /MT /EHsc /LD LiteTaskbarTap.cpp /Fe:LiteTaskbarTap.dll /link /MANIFEST:EMBED,ID=2 "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'" comctl32.lib user32.lib gdi32.lib advapi32.lib oleaut32.lib WindowsApp.lib
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++20 /W4 /wd4100 /DUNICODE /D_UNICODE /O1 /MT /EHsc LiteTaskbar.cpp LiteTaskbar.res /Fe:LiteTaskbar.exe /link /SUBSYSTEM:WINDOWS user32.lib dwmapi.lib advapi32.lib comdlg32.lib uxtheme.lib gdi32.lib shell32.lib
if errorlevel 1 exit /b 1

del *.obj *.lib *.exp LiteTaskbar.res 2>nul
echo BUILD_OK
