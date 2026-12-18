#include "launch_options.hpp"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QSettings>
#include <stdexcept>

namespace vqt {

LaunchOptions launchOptions(const QStringList &arguments, const QString &path) {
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
  const QCommandLineOption mouseOption(
      QStringLiteral("mouse"), QStringLiteral("Use standard mouse input"));
  parser.addOption(mouseOption);
  parser.process(arguments);

  const QFileInfo file(path);
  if (file.exists() && (!file.isFile() || !file.isReadable())) {
    throw std::invalid_argument("Cannot read " + path.toStdString());
  }
  QSettings settings(path, QSettings::IniFormat);
  auto value = [&](const QCommandLineOption &option, const QString &key) {
    return parser.isSet(option)
               ? parser.value(option)
               : settings.value(key, parser.value(option)).toString();
  };
  LaunchOptions result;
  result.domain = value(domainOption, "viewer/domain");
  result.uri = value(uriOption, "viewer/uri");
  result.ptpConfig = parser.value(ptpConfigOption);
  result.invertScroll = parser.isSet(invertPtpScrollOption);
  result.logGestures = parser.isSet(logPtpOption);

  struct Backend {
    const QCommandLineOption &option;
    const char *name;
    Touchpad type;
  };
  const Backend backends[] = {
      {mouseOption, "mouse", Touchpad::Mouse},
      {nativePtpOption, "native", Touchpad::Native},
      {ptpRelayOption, "relay", Touchpad::Relay},
      {syntheticTouchOption, "synthetic", Touchpad::Synthetic},
  };
  const auto saved = settings.value("viewer/touchpad", "mouse").toString();
  const Backend *cli = nullptr;
  const Backend *configured = nullptr;
  for (const auto &backend : backends) {
    if (parser.isSet(backend.option)) {
      if (cli) {
        throw std::invalid_argument("Choose one of --mouse, --ptp-native, "
                                    "--ptp-relay or --enable-synthetic-touch");
      }
      cli = &backend;
    }
    if (saved == backend.name) {
      configured = &backend;
    }
  }
  const auto *selected = cli ? cli : configured;
  if (!selected) {
    throw std::invalid_argument(
        "viewer/touchpad must be mouse, native, relay or synthetic");
  }
  result.touchpad = selected->type;

  if (settings.status() != QSettings::NoError) {
    throw std::invalid_argument("Cannot read " + path.toStdString());
  }
  if (result.domain.trimmed().isEmpty() || result.uri.trimmed().isEmpty() ||
      result.domain.contains(QChar::Null) || result.uri.contains(QChar::Null)) {
    throw std::invalid_argument("A libvirt URI and domain name are required");
  }
  return result;
}

} // namespace vqt
