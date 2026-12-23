@echo off
setlocal

if not defined QT_ROOT (
    echo Set QT_ROOT to the Qt installation prefix.
    exit /b 1
)

if exist "%QT_ROOT%\dll\Qt5Core.dll" (
    set "QT_DLL_DIR=%QT_ROOT%\dll"
    set "QT_PLUGIN_DIR=%QT_ROOT%\dll"
) else (
    set "QT_DLL_DIR=%QT_ROOT%\bin"
    set "QT_PLUGIN_DIR=%QT_ROOT%\plugins"
)

set "PATH=%QT_DLL_DIR%;%PATH%"
set "QT_PLUGIN_PATH=%QT_PLUGIN_DIR%"
set "QT_QPA_PLATFORM_PLUGIN_PATH=%QT_PLUGIN_DIR%\platforms"
start "" "%~dp0build-msvc-x86\OpenJ7Studio.exe" %*
