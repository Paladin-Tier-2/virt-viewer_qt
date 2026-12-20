#pragma once

#include <exception>
#include <functional>

class QApplication;
class QElapsedTimer;
class QLocalServer;
class QString;

namespace vqt {

struct LaunchOptions;

int runViewerSession(QApplication &app, const LaunchOptions &options,
                     QLocalServer &instance, const QString &title,
                     bool interactive, const QElapsedTimer &startup,
                     const std::function<void(const std::exception &)> &reportError);

} // namespace vqt
