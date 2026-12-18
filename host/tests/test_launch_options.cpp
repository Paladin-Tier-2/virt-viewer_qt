#include "launch_options.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <stdexcept>

using vqt::Touchpad;

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir dir;
  if (!dir.isValid()) {
    return 1;
  }
  const auto path = dir.filePath("viewer.ini");
  auto parse = [&](QStringList args = {}) {
    args.prepend("virt-viewer-qt");
    return vqt::launchOptions(args, path);
  };
  auto defaults = parse();
  if (defaults.domain != "win10" || defaults.uri != "qemu:///system" ||
      defaults.touchpad != Touchpad::Mouse) {
    return 2;
  }
  QFile config(path);
  if (!config.open(QIODevice::WriteOnly) ||
      config.write(
          "[viewer]\nuri=test:///default\ndomain=demo\ntouchpad=native\n") <
          0) {
    return 3;
  }
  config.close();
  auto saved = parse();
  if (saved.domain != "demo" || saved.uri != "test:///default" ||
      saved.touchpad != Touchpad::Native) {
    return 4;
  }
  auto cli = parse({"-d", "other", "-u", "mock:///test", "--ptp-relay",
                    "--invert-ptp-scroll", "--log-ptp-gestures", "--ptp-config",
                    "custom.ini"});
  if (cli.domain != "other" || cli.uri != "mock:///test" ||
      cli.touchpad != Touchpad::Relay || !cli.invertScroll ||
      !cli.logGestures || cli.ptpConfig != "custom.ini" ||
      parse({"--mouse"}).touchpad != Touchpad::Mouse ||
      parse({"--enable-synthetic-touch"}).touchpad != Touchpad::Synthetic) {
    return 5;
  }
  auto invalid = [&](QStringList args) {
    try {
      parse(args);
      return false;
    } catch (const std::invalid_argument &) {
      return true;
    }
  };
  if (!invalid({"--ptp-native", "--ptp-relay"}) || !invalid({"--domain", ""}) ||
      !invalid({"--uri", " "})) {
    return 6;
  }
  if (!config.open(QIODevice::WriteOnly) ||
      config.write("[viewer]\ntouchpad=typo\n") < 0) {
    return 7;
  }
  config.close();
  return invalid({}) && parse({"--ptp-native"}).touchpad == Touchpad::Native
             ? 0
             : 8;
}
