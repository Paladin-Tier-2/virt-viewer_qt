#pragma once

#include <QStringList>

namespace vqt {

enum class Touchpad {
    Mouse,
    Native
};

enum class ClipboardMode {
    Off,
    Dbus,
    Tcp
};

struct LaunchOptions {
    QString domain;
    QString uri;
    Touchpad touchpad        = Touchpad::Mouse;
    ClipboardMode clipboard  = ClipboardMode::Dbus;
    QString clipboardChannel = QStringLiteral("org.local.touchpad.0");
    bool invertScroll        = false;
    bool logGestures         = false;
    QString ptpConfig;
    double mouseScrollGain = 1.0;
};

LaunchOptions launchOptions(const QStringList &arguments, const QString &path);

} // namespace vqt
