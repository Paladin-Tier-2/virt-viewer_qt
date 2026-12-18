#include "bridge_client.hpp"
#include "display_widget.hpp"
#include "libvirt_fd.hpp"
#include "main_window.hpp"
#include "ptp_relay.hpp"
#include "qemu_dbus.hpp"
#include "viewer_instance.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QSurfaceFormat>
#include <QThread>
#include <QTimer>

#include <exception>
#include <iostream>
#include <memory>
#include <string>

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

  QCommandLineParser parser;
  parser.setApplicationDescription(
      QStringLiteral("Native Qt display for a QEMU D-Bus console"));
  parser.addHelpOption();
  parser.addVersionOption();
  const QCommandLineOption domainOption(
      {QStringLiteral("d"), QStringLiteral("domain")},
      QStringLiteral("Libvirt domain name"), QStringLiteral("name"),
      QStringLiteral("win10"));
  const QCommandLineOption uriOption(
      {QStringLiteral("u"), QStringLiteral("uri")},
      QStringLiteral("Libvirt connection URI"), QStringLiteral("uri"),
      QStringLiteral("qemu:///system"));
  const QCommandLineOption syntheticTouchOption(
      QStringLiteral("enable-synthetic-touch"),
      QStringLiteral(
          "Enable legacy touchscreen gesture injection (experimental)"));
  parser.addOption(syntheticTouchOption);
  const QCommandLineOption ptpRelayOption(
      QStringLiteral("ptp-relay"),
      QStringLiteral("Enable the experimental native PTP relay"));
  const QCommandLineOption invertPtpScrollOption(
      QStringLiteral("invert-ptp-scroll"),
      QStringLiteral("Reverse experimental PTP scroll direction"));
  const QCommandLineOption logPtpOption(
      QStringLiteral("log-ptp-gestures"),
      QStringLiteral("Log experimental PTP input events"));
  const QCommandLineOption nativePtpOption(
      QStringLiteral("ptp-native"),
      QStringLiteral("Connect to native QEMU usb-ptp"));
  const QCommandLineOption ptpConfigOption(
      QStringLiteral("ptp-config"), QStringLiteral("PTP settings INI file"),
      QStringLiteral("path"));
  parser.addOption(nativePtpOption);
  parser.addOption(ptpConfigOption);
  parser.addOption(ptpRelayOption);
  parser.addOption(invertPtpScrollOption);
  parser.addOption(logPtpOption);
  parser.addOption(domainOption);
  parser.addOption(uriOption);
  parser.process(app);
  const int inputBackends = int(parser.isSet(ptpRelayOption)) +
                            int(parser.isSet(nativePtpOption)) +
                            int(parser.isSet(syntheticTouchOption));
  if (inputBackends > 1) {
    std::cerr << "Choose one of --ptp-native, --ptp-relay or "
                 "--enable-synthetic-touch\n";
    return 2;
  }

  const QString domain = parser.value(domainOption);
  const QString uri = parser.value(uriOption);
  const auto title = domain + QStringLiteral(" — virt-viewer-qt");
  auto reportError = [&](const std::exception &error) {
    std::cerr << "virt-viewer-qt: " << error.what() << '\n';
    if (app.platformName() != "offscreen" && app.platformName() != "minimal") {
      QMessageBox box(QMessageBox::Critical, title,
                      QString::fromUtf8(error.what()));
      box.setTextFormat(Qt::PlainText);
      box.exec();
    }
  };
  QLocalServer instance;
  try {
    if (!vqt::claimViewer(instance, uri, domain)) {
      return 0;
    }
  } catch (const std::exception &error) {
    reportError(error);
    return 1;
  }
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
  std::unique_ptr<vqt::QemuDbusClient> client;
  std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel(
      g_cancellable_new(), &g_object_unref);
  QTimer handshakeTimeout;
  handshakeTimeout.setSingleShot(true);
  QObject::connect(&handshakeTimeout, &QTimer::timeout, &window,
                   [&] { g_cancellable_cancel(cancel.get()); });
  std::exception_ptr failure;
  std::unique_ptr<QThread> worker(QThread::create([&] {
    try {
      auto fd =
          vqt::openLibvirtGraphicsFd(uri.toStdString(), domain.toStdString());
      std::clog << "Acquired libvirt graphics FD for " << domain.toStdString()
                << " at " << startup.elapsed() << " ms\n";
      QMetaObject::invokeMethod(
          &handshakeTimeout, [&] { handshakeTimeout.start(15000); },
          Qt::QueuedConnection);
      client =
          std::make_unique<vqt::QemuDbusClient>(std::move(fd), cancel.get());
    } catch (...) {
      failure = std::current_exception();
    }
  }));

  QTimer slowStart;
  slowStart.setSingleShot(true);
  QObject::connect(&slowStart, &QTimer::timeout, &window, [&] {
    display->setCursor(Qt::BusyCursor);
    window.show();
  });
  QObject::connect(worker.get(), &QThread::finished, &window, [&] {
    worker->wait();
    handshakeTimeout.stop();
    slowStart.stop();
    display->unsetCursor();
    try {
      if (failure) {
        std::rethrow_exception(failure);
      }
      if (parser.isSet(ptpRelayOption) || parser.isSet(nativePtpOption)) {
        ptpRelay = std::make_unique<vqt::PtpRelay>(
            parser.isSet(invertPtpScrollOption), parser.isSet(logPtpOption),
            parser.isSet(nativePtpOption), parser.value(ptpConfigOption));
      }
      bridge = std::make_unique<vqt::BridgeClient>();
      client->startListening(display->listenerCallbacks());
      display->setPtpRelay(ptpRelay.get());
      display->setQemuClient(client.get());
      display->setBridgeClient(bridge.get());
      display->setSyntheticTouchEnabled(parser.isSet(syntheticTouchOption));
      window.show();
      std::clog << "Viewer ready at " << startup.elapsed() << " ms\n";
    } catch (const std::exception &error) {
      reportError(error);
      app.exit(1);
    }
  });
  slowStart.start(350);
  worker->start();
  const int result = app.exec();
  g_cancellable_cancel(cancel.get());
  worker->wait();
  display->setQemuClient(nullptr);
  display->setBridgeClient(nullptr);
  if (ptpRelay) {
    ptpRelay->cancel();
    display->setPtpRelay(nullptr);
  }
  return result;
}
