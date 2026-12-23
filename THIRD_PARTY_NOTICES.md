# Сторонние компоненты

## Qt 5.15.8

Windows-архив содержит динамические библиотеки Qt 5.15.8 (`Qt5Core.dll`,
`Qt5Gui.dll`, `Qt5Widgets.dll`) и платформенный плагин `qwindows.dll`.
Лицензионные условия Qt зависят от компонента; текст LGPL v3 находится в
`LICENSES/LGPL-3.0.txt`. Подробности и сведения о сторонних компонентах Qt:
<https://www.qt.io/development/open-source-lgpl-obligations>.

Исходный код Qt в релизный архив не входит. Исходный пакет Qt 5.15.8 доступен
на официальном сайте:
<https://download.qt.io/archive/qt/5.15/5.15.8/single/qt-everywhere-opensource-src-5.15.8.zip>.

## Microsoft Visual C++ Runtime

В архив включены `MSVCP140.dll`, `MSVCP140_1.dll` и `VCRUNTIME140.dll`,
необходимые этой сборке. DLL взяты из каталога Visual C++ Redistributable
для x86. Их распространение регулируется условиями лицензии Visual Studio:
<https://learn.microsoft.com/cpp/windows/redistributing-visual-cpp-files>.
