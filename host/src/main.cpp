#include "bridge_client.hpp"
#include "display_widget.hpp"
#include "launch_options.hpp"
#include "libvirt_fd.hpp"
#include "main_window.hpp"
#include "ptp_relay.hpp"
#include "qemu_dbus.hpp"
#include "viewer_instance.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QLocalSocket>
#include <QMessageBox>
#include <QPromise>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTimer>

#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

int main(int argc, char *argv[]) {
  QElapsedTimer startup;
  startup.start();
  QSurfaceFormat format;
  format.setRenderableType(QSurfaceFormat::OpenGL);
  format.setVersion(3, 3);
  format.setProfile(QSurfaceFormat::CoreProfile);
  QSurfaceFormat::setDefaultFormat(format);

  QApplication app(argc, argv);
  QCoreApplication::setApplicationName(QStringLiteral("virt-viewer-qt"));
  QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

  app.setDesktopFileName(QStringLiteral("virt-viewer-qt"));
  QString title = app.applicationName();
  const bool interactive =
      app.platformName() != "offscreen" && app.platformName() != "minimal";
  auto reportError = [&](const std::exception &error) {
    std::cerr << "virt-viewer-qt: " << error.what() << '\n';
    if (interactive) {
      QMessageBox box(QMessageBox::Critical, title,
                      QString::fromUtf8(error.what()));
      box.setTextFormat(Qt::PlainText);
      box.exec();
    }
  };
  vqt::LaunchOptions options;
  try {
    options = vqt::launchOptions(
        app.arguments(),
        QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
            QStringLiteral("/virt-viewer-qt/viewer.ini"));
  } catch (const std::invalid_argument &error) {
    reportError(error);
    return 2;
  }
  const auto &domain = options.domain;
  const auto &uri = options.uri;
  title = domain + QStringLiteral(" — virt-viewer-qt");
  QLocalServer instance;
  try {
    if (!vqt::claimViewer(instance, uri, domain)) {
      return 0;
    }
  } catch (const std::exception &error) {
    reportError(error);
    return 1;
  }

  std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel(
      g_cancellable_new(), &g_object_unref);
  QTimer handshakeTimeout;
  handshakeTimeout.setSingleShot(true);
  QObject::connect(&handshakeTimeout, &QTimer::timeout, &app,
                   [&] { g_cancellable_cancel(cancel.get()); });

  // Overlap libvirt and QEMU negotiation with widget construction. A future
  // also covers the case where the worker finishes before the window exists.
  using Client = std::unique_ptr<vqt::QemuDbusClient>;
  QPromise<Client> connection;
  connection.start();
  std::jthread worker([&](std::stop_token stop) {
    try {
      auto fd = vqt::openLibvirtGraphicsFd(uri.toStdString(),
                                           domain.toStdString(), stop);
      std::clog << "Acquired libvirt graphics FD for " << domain.toStdString()
                << " at " << startup.elapsed() << " ms\n";
      QMetaObject::invokeMethod(
          &handshakeTimeout, [&] { handshakeTimeout.start(15000); },
          Qt::QueuedConnection);
      connection.addResult(
          std::make_unique<vqt::QemuDbusClient>(std::move(fd), cancel.get()));
    } catch (...) {
      connection.setException(std::current_exception());
    }
    connection.finish();
  });

  auto *display = new vqt::DisplayWidget();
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

  std::unique_ptr<vqt::PtpRelay> ptpRelay;
  std::unique_ptr<vqt::BridgeClient> bridge;
  Client client;
  QFutureWatcher<Client> watcher;
  QTimer slowStart;
  slowStart.setSingleShot(true);
  QObject::connect(&slowStart, &QTimer::timeout, &window, [&] {
    display->setCursor(Qt::BusyCursor);
    window.show();
  });
  QObject::connect(&watcher, &QFutureWatcher<Client>::finished, &window, [&] {
    handshakeTimeout.stop();
    slowStart.stop();
    display->unsetCursor();
    try {
      client = watcher.future().takeResult();
      if (options.touchpad == vqt::Touchpad::Relay ||
          options.touchpad == vqt::Touchpad::Native) {
        ptpRelay = std::make_unique<vqt::PtpRelay>(
            options.invertScroll, options.logGestures,
            options.touchpad == vqt::Touchpad::Native, options.ptpConfig);
      }
      bridge = std::make_unique<vqt::BridgeClient>();
      client->startListening(display->listenerCallbacks());
      display->setPtpRelay(ptpRelay.get());
      display->setQemuClient(client.get());
      display->setBridgeClient(bridge.get());
      display->setSyntheticTouchEnabled(options.touchpad ==
                                        vqt::Touchpad::Synthetic);
      window.show();
      std::clog << "Viewer ready at " << startup.elapsed() << " ms\n";
    } catch (const std::exception &error) {
      if (g_cancellable_is_cancelled(cancel.get())) {
        reportError(
            std::runtime_error("Timed out connecting to the QEMU display"));
      } else {
        reportError(error);
      }
      app.exit(1);
    }
  });
  if (interactive) {
    slowStart.start(350);
  }
  watcher.setFuture(connection.future());
  const int result = app.exec();
  g_cancellable_cancel(cancel.get());
  worker.request_stop();
  display->setQemuClient(nullptr);
  display->setBridgeClient(nullptr);
  if (ptpRelay) {
    ptpRelay->cancel();
    display->setPtpRelay(nullptr);
  }
  return result;
}
