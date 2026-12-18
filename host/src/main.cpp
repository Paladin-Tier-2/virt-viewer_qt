#include "display_widget.hpp"
#include "bridge_client.hpp"
#include "ptp_relay.hpp"
#include "libvirt_fd.hpp"
#include "main_window.hpp"
#include "qemu_dbus.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QSurfaceFormat>

#include <exception>
#include <iostream>
#include <memory>
#include <string>

int main(int argc, char *argv[]) {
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
      QStringLiteral("Enable legacy touchscreen gesture injection (experimental)"));
  parser.addOption(syntheticTouchOption);
  const QCommandLineOption ptpRelayOption(
      QStringLiteral("ptp-relay"), QStringLiteral("Enable the experimental native PTP relay"));
  const QCommandLineOption invertPtpScrollOption(
      QStringLiteral("invert-ptp-scroll"), QStringLiteral("Reverse experimental PTP scroll direction"));
  const QCommandLineOption logPtpOption(
      QStringLiteral("log-ptp-gestures"), QStringLiteral("Log experimental PTP input events"));
  const QCommandLineOption nativePtpOption(
      QStringLiteral("ptp-native"), QStringLiteral("Connect to native QEMU usb-ptp"));
  const QCommandLineOption ptpConfigOption(
      QStringLiteral("ptp-config"), QStringLiteral("PTP settings INI file"), QStringLiteral("path"));
  parser.addOption(nativePtpOption);
  parser.addOption(ptpConfigOption);
  parser.addOption(ptpRelayOption);
  parser.addOption(invertPtpScrollOption);
  parser.addOption(logPtpOption);
  parser.addOption(domainOption);
  parser.addOption(uriOption);
  parser.process(app);
  const int inputBackends = int(parser.isSet(ptpRelayOption)) +
      int(parser.isSet(nativePtpOption)) + int(parser.isSet(syntheticTouchOption));
  if (inputBackends > 1) {
    std::cerr << "Choose one of --ptp-native, --ptp-relay or --enable-synthetic-touch\n";
    return 2;
  }

  try {
    const std::string domainName = parser.value(domainOption).toStdString();
    auto graphicsFd = vqt::openLibvirtGraphicsFd(
        parser.value(uriOption).toStdString(), domainName);
    std::clog << "Acquired libvirt graphics FD for " << domainName << '\n';
    std::unique_ptr<vqt::PtpRelay> ptpRelay;
    if (parser.isSet(ptpRelayOption) || parser.isSet(nativePtpOption)) {
      ptpRelay = std::make_unique<vqt::PtpRelay>(
          parser.isSet(invertPtpScrollOption), parser.isSet(logPtpOption),
          parser.isSet(nativePtpOption), parser.value(ptpConfigOption));
    }
    auto *display = new vqt::DisplayWidget();
    display->setPtpRelay(ptpRelay.get());
    vqt::BridgeClient bridge;
    auto client = std::make_unique<vqt::QemuDbusClient>(
        graphicsFd.release(), display->listenerCallbacks());
    display->setQemuClient(client.get());
    display->setBridgeClient(&bridge);
    display->setSyntheticTouchEnabled(parser.isSet(syntheticTouchOption));
    vqt::MainWindow window(display);
    window.show();
    const int result = app.exec();
    display->setQemuClient(nullptr);
    display->setBridgeClient(nullptr);
    if (ptpRelay) {
      ptpRelay->cancel();
      display->setPtpRelay(nullptr);
    }
    client.reset();
    return result;
  } catch (const std::exception &error) {
    std::cerr << "virt-viewer-qt: " << error.what() << '\n';
    return 1;
  }
}

