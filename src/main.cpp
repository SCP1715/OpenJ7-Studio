#include "mainwindow.h"

#include <QApplication>
#include <QIcon>
#include <memory>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <array>
#include <string>
#endif

namespace {

void setQtPluginPaths()
{
#ifdef _WIN32
    const HMODULE qtCore = GetModuleHandleW(L"Qt5Core.dll");
    if (!qtCore)
        return;

    std::array<wchar_t, 32768> modulePath{};
    const DWORD length = GetModuleFileNameW(qtCore, modulePath.data(),
                                            static_cast<DWORD>(modulePath.size()));
    if (length == 0 || length >= modulePath.size())
        return;

    std::wstring pluginPath(modulePath.data(), length);
    const size_t separator = pluginPath.find_last_of(L"\\/");
    if (separator == std::wstring::npos)
        return;
    pluginPath.resize(separator);

    const std::wstring platformPath = pluginPath + L"\\platforms";
    SetEnvironmentVariableW(L"QT_PLUGIN_PATH", pluginPath.c_str());
    SetEnvironmentVariableW(L"QT_QPA_PLATFORM_PLUGIN_PATH", platformPath.c_str());
#endif
}

}

int main(int argc, char *argv[])
{
    setQtPluginPaths();
    auto application = std::make_unique<QApplication>(argc, argv);
    QApplication::setApplicationName(QStringLiteral("OpenJ7 Studio"));
    QApplication::setOrganizationName(QStringLiteral("OpenJ7"));
    application->setWindowIcon(QIcon(QStringLiteral(":/openj7/studio-icon.png")));

    auto window = std::make_unique<MainWindow>();
    window->show();
    return application->exec();
}
