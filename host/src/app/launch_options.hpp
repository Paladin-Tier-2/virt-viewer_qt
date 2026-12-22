#pragma once

#include <QStringList>

namespace vqt {

enum class Touchpad {
    Mouse,
    Native
};

struct LaunchOptions {
    QString domain;
    QString uri;
    Touchpad touchpad = Touchpad::Mouse;
    bool invertScroll = false;
    bool logGestures  = false;
    QString ptpConfig;
    double mouseScrollGain = 1.0;
};

LaunchOptions launchOptions(const QStringList &arguments, const QString &path);

} // namespace vqt
