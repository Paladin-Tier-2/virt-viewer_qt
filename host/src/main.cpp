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
  parser.addOption(ptpRelayOption);
  parser.addOption(invertPtpScrollOption);
  parser.addOption(logPtpOption);
  parser.addOption(domainOption);
  parser.addOption(uriOption);
  parser.process(app);
  if (parser.isSet(ptpRelayOption) && parser.isSet(syntheticTouchOption)) {
    std::cerr << "Choose either --ptp-relay or --enable-synthetic-touch, not both\n";
    return 2;
  }

  try {
    const std::string domainName = parser.value(domainOption).toStdString();
    const int graphicsFd = vqt::openLibvirtGraphicsFd(
        parser.value(uriOption).toStdString(), domainName);
    std::clog << "Acquired libvirt graphics FD for " << domainName << '\n';
    std::unique_ptr<vqt::PtpRelay> ptpRelay;
    if (parser.isSet(ptpRelayOption)) {
      ptpRelay = std::make_unique<vqt::PtpRelay>(
          parser.isSet(invertPtpScrollOption), parser.isSet(logPtpOption));
    }
    auto *display = new vqt::DisplayWidget();
    display->setPtpRelay(ptpRelay.get());
    vqt::BridgeClient bridge;
    auto client = std::make_unique<vqt::QemuDbusClient>(
        graphicsFd, display->listenerCallbacks());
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
