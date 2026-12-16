#include "display_widget.hpp"
#include "bridge_client.hpp"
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
  parser.addOption(domainOption);
  parser.addOption(uriOption);
  parser.process(app);

  try {
    const std::string domainName = parser.value(domainOption).toStdString();
    const int graphicsFd = vqt::openLibvirtGraphicsFd(
        parser.value(uriOption).toStdString(), domainName);
    std::clog << "Acquired libvirt graphics FD for " << domainName << '\n';
    auto *display = new vqt::DisplayWidget();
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
    client.reset();
    return result;
  } catch (const std::exception &error) {
    std::cerr << "virt-viewer-qt: " << error.what() << '\n';
    return 1;
  }
}
