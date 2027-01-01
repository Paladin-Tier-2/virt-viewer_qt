#include "app/launch_options.hpp"
#include "app/viewer_instance.hpp"
#include "app/viewer_session.hpp"
#include "display/fullscreen_texture_renderer.hpp"
#include "vm/libvirt_fd.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QMessageBox>
#include <QOffscreenSurface>
#include <QStandardPaths>
#include <QSurfaceFormat>

#include <csignal>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
void checkGraphicsContext(const vqt::Gpu &gpu) {
    QOpenGLContext context;
    context.setFormat(QSurfaceFormat::defaultFormat());
    if (!context.create()) throw std::runtime_error("Creating the selected GPU context failed");
    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface))
        throw std::runtime_error("Cannot activate the selected GPU");

    vqt::verifyViewerGpu(context, gpu);
    context.doneCurrent();
}
} // namespace

int main(int argc, char *argv[]) {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    QElapsedTimer startup;
    startup.start();
    QCoreApplication::setApplicationName(QStringLiteral("virt-viewer-qt"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    const auto path = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
                      QStringLiteral("/virt-viewer-qt/viewer.ini");

    // Wayland can choose its EGL vendor in the QApplication constructor.
    vqt::LaunchOptions target;
    vqt::Gpu gpu;
    std::exception_ptr gpuError;
    try {
        QStringList args;
        for (int i = 0; i < argc; ++i)
            args.append(QString::fromLocal8Bit(argv[i]));
        target = vqt::launchOptions(args, path, true);
        gpu    = vqt::domainGpu(target.uri.toStdString(), target.domain.toStdString(),
                                target.requestedGpu);
        vqt::configureViewerGpu(gpu);
    } catch (const std::exception &) {
        gpuError = std::current_exception();
    }

    QSurfaceFormat::setDefaultFormat(vqt::viewerSurfaceFormat(gpu.name == "nvidia"));
    QApplication app(argc, argv);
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
        options = vqt::launchOptions(app.arguments(), path);
    } catch (const std::exception &error) {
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
        if (gpuError) std::rethrow_exception(gpuError);
        if (target.requestedGpu != options.requestedGpu || target.uri != options.uri ||
            target.domain != options.domain)
            throw std::runtime_error("VM selection changed during startup. Reopen the viewer.");
        options.gpu = gpu;
        if (!options.gpu.name.isEmpty()) checkGraphicsContext(options.gpu);
    } catch (const std::exception &error) {
        reportError(error);
        return 1;
    }

    return vqt::runViewerSession(app, options, instance, title, interactive, startup, reportError);
}
