#pragma once

#include <QStringList>

namespace vqt {

enum class Touchpad { Mouse, Native, Relay, Synthetic };

struct LaunchOptions {
  QString domain;
  QString uri;
  Touchpad touchpad = Touchpad::Mouse;
  bool invertScroll = false;
  bool logGestures = false;
  QString ptpConfig;
};

LaunchOptions launchOptions(const QStringList &arguments, const QString &path);

} // namespace vqt
