@echo off
setlocal

if not defined QT_ROOT (
    echo Set QT_ROOT to the Qt installation prefix.
    exit /b 1
)

cmake -S . -B build-msvc-x86 -G Ninja -DQt5_DIR="%QT_ROOT%\lib\cmake\Qt5" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b %errorlevel%

cmake --build build-msvc-x86 --config Release
exit /b %errorlevel%
