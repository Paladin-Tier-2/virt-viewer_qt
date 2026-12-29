#include "app/launch_options.hpp"
#include "app/viewer_instance.hpp"
#include "app/viewer_session.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QMessageBox>
#include <QStandardPaths>
#include <QSurfaceFormat>

#include <csignal>
#include <exception>
#include <iostream>
#include <stdexcept>

int main(int argc, char *argv[]) {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    QElapsedTimer startup;
    startup.start();
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(3, 3);
    // QEMU paces updates. Waiting for a swap here also stalls input and
    // fence dispatch on the GUI thread while KWin schedules presentation.
    format.setSwapInterval(0);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(format);

    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("virt-viewer-qt"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    app.setDesktopFileName(QStringLiteral("virt-viewer-qt"));
    QString title          = app.applicationName();
    const bool interactive = app.platformName() != "offscreen" && app.platformName() != "minimal";
    auto reportError       = [&](const std::exception &error) {
        std::cerr << "virt-viewer-qt: " << error.what() << '\n';
        if (interactive) {
            QMessageBox box(QMessageBox::Critical, title, QString::fromUtf8(error.what()));
            box.setTextFormat(Qt::PlainText);
            box.exec();
        }
    };
    vqt::LaunchOptions options;
    try {
        options = vqt::launchOptions(
            app.arguments(), QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
                                 QStringLiteral("/virt-viewer-qt/viewer.ini"));
    } catch (const std::invalid_argument &error) {
        reportError(error);
        return 2;
    }
    const auto &domain = options.domain;
    const auto &uri    = options.uri;
    title              = domain + QStringLiteral(" — virt-viewer-qt");
    QLocalServer instance;
    try {
        if (!vqt::claimViewer(instance, uri, domain)) {
            return 0;
        }
    } catch (const std::exception &error) {
        reportError(error);
        return 1;
    }

    return vqt::runViewerSession(app, options, instance, title, interactive, startup, reportError);
}
