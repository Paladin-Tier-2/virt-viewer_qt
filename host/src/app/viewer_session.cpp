#include "app/viewer_session.hpp"
#include "app/launch_options.hpp"
#include "app/main_window.hpp"
#include "clipboard/bridge_client.hpp"
#include "display/display_widget.hpp"
#include "input/ptp_input.hpp"
#include "vm/libvirt_fd.hpp"
#include "vm/qemu_dbus.hpp"

#include <QApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPromise>
#include <QThread>
#include <QTimer>

#include <iostream>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <utility>

namespace vqt {

namespace {
constexpr int HandshakeTimeoutMs   = 15000;
constexpr int StartupDialogDelayMs = 350;
} // namespace

int runViewerSession(QApplication &app, const LaunchOptions &options, QLocalServer &instance,
                     const QString &title, bool interactive, const QElapsedTimer &startup,
                     const std::function<void(const std::exception &)> &reportError) {
    const auto &domain = options.domain;
    const auto &uri    = options.uri;

    std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel(g_cancellable_new(),
                                                                    &g_object_unref);
    QTimer handshakeTimeout;
    handshakeTimeout.setSingleShot(true);
    QObject::connect(&handshakeTimeout, &QTimer::timeout, &app,
                     [&] { g_cancellable_cancel(cancel.get()); });

    // Overlap libvirt and QEMU negotiation with widget construction. A future
    // also covers the case where the worker finishes before the window exists.
    struct Session {
        std::unique_ptr<vqt::PtpInput> ptpInput;
        std::unique_ptr<vqt::QemuDbusClient> client;
        vqt::UniqueFd clipboardFd;
    };

    QPromise<Session> connection;
    connection.start();
    std::stop_source stop;
    std::unique_ptr<QThread> worker(QThread::create([&] {
        try {
            auto fd = vqt::openLibvirtGraphicsFd(uri.toStdString(), domain.toStdString(),
                                                 stop.get_token(), options.gpu);
            std::clog << "Acquired libvirt graphics FD for " << domain.toStdString() << " at "
                      << startup.elapsed() << " ms\n";
            // RegisterListener can make QEMU wait for our listener to service
            // proxy requests. Finish the PTP exchange before entering that phase.
            Session pending;
            if (options.touchpad == vqt::Touchpad::Native) {
                pending.ptpInput = std::make_unique<vqt::PtpInput>(
                    options.invertScroll, options.logGestures, options.ptpConfig);
            }
            QMetaObject::invokeMethod(&handshakeTimeout, [&] {
                handshakeTimeout.start(HandshakeTimeoutMs);
            }, Qt::QueuedConnection);
            pending.client = std::make_unique<vqt::QemuDbusClient>(std::move(fd), cancel.get());
            if (options.clipboard == vqt::ClipboardMode::Dbus) {
                pending.clipboardFd = pending.client->openChardev(
                    options.clipboardChannel.toStdString(), cancel.get());
            }
            pending.client->connectListener(cancel.get());
            if (pending.ptpInput) {
                pending.ptpInput->moveToThread(app.thread());
            }
            connection.addResult(std::move(pending));
        } catch (...) {
            connection.setException(std::current_exception());
        }
        connection.finish();
    }));
    worker->start();

    auto *display = new vqt::DisplayWidget();
    display->setMouseScrollGain(options.mouseScrollGain);
    vqt::MainWindow window(display);
    window.setWindowTitle(title);
    QObject::connect(&instance, &QLocalServer::newConnection, &window, [&] {
        while (auto *peer = instance.nextPendingConnection()) {
            peer->deleteLater();
        }
        if (auto *dialog = QApplication::activeModalWidget()) {
            dialog->activateWindow();
        } else if (window.isVisible()) {
            window.setWindowState(window.windowState() & ~Qt::WindowMinimized);
            window.show();
            window.activateWindow();
        }
    });

    Session session;
    window.setCloseHandler([&] {
        return !session.client || session.client->prepareClose([&window] {
            QTimer::singleShot(0, &window, [&window] { window.close(); });
        });
    });
    std::unique_ptr<vqt::BridgeClient> bridge;
    QFutureWatcher<Session> watcher;
    QTimer slowStart;
    slowStart.setSingleShot(true);
    QObject::connect(&slowStart, &QTimer::timeout, &window, [&] {
        display->setCursor(Qt::BusyCursor);
        window.show();
    });
    QObject::connect(&watcher, &QFutureWatcher<Session>::finished, &window, [&] {
        handshakeTimeout.stop();
        slowStart.stop();
        display->unsetCursor();
        try {
            session = watcher.future().takeResult();
            if (options.clipboard == vqt::ClipboardMode::Dbus) {
                if (session.clipboardFd) {
                    bridge = vqt::BridgeClient::fromFd(std::move(session.clipboardFd));
                } else {
                    qInfo() << "No QEMU D-Bus chardev" << options.clipboardChannel
                            << "found; clipboard sync disabled";
                }
            } else if (options.clipboard == vqt::ClipboardMode::Tcp) {
                bridge = vqt::BridgeClient::connectTcp();
            }
            session.client->startListening(display->listenerCallbacks());
            display->setPtpInput(session.ptpInput.get());
            display->setQemuClient(session.client.get());
            window.show();
            std::clog << "Viewer ready at " << startup.elapsed() << " ms\n";
        } catch (const std::exception &error) {
            if (g_cancellable_is_cancelled(cancel.get())) {
                reportError(std::runtime_error("Timed out connecting to the QEMU display"));
            } else {
                reportError(error);
            }
            app.exit(1);
        }
    });
    if (interactive) {
        slowStart.start(StartupDialogDelayMs);
    }
    watcher.setFuture(connection.future());
    const int result = app.exec();
    g_cancellable_cancel(cancel.get());
    stop.request_stop();
    worker->wait();
    display->setQemuClient(nullptr);
    if (session.ptpInput) {
        session.ptpInput->cancel();
        display->setPtpInput(nullptr);
    }
    return result;
}

} // namespace vqt
