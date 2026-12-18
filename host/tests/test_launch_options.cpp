#include "launch_options.hpp"
#include "test_support.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

using vqt::Touchpad;

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir dir;
  CHECK(dir.isValid());
  const auto path = dir.filePath("viewer.ini");
  auto parse = [&](QStringList args = {}) {
    args.prepend("virt-viewer-qt");
    return vqt::launchOptions(args, path);
  };
  auto invalid = [&](QStringList args) {
    try {
      parse(args);
      return false;
    } catch (const std::invalid_argument &) {
      return true;
    }
  };
  auto save = [&](const QByteArray &contents) {
    QFile config(path);
    CHECK(config.open(QIODevice::WriteOnly));
    CHECK(config.write(contents) == contents.size());
  };

  const auto defaults = parse();
  CHECK(defaults.domain == "win10");
  CHECK(defaults.uri == "qemu:///system");
  CHECK(defaults.touchpad == Touchpad::Mouse);

  save("[viewer]\nuri=test:///default\ndomain=demo\ntouchpad=native\n");
  const auto saved = parse();
  CHECK(saved.domain == "demo");
  CHECK(saved.uri == "test:///default");
  CHECK(saved.touchpad == Touchpad::Native);

  const auto cli = parse({"-d", "other", "-u", "mock:///test", "--ptp-native",
                          "--invert-ptp-scroll", "--log-ptp-gestures",
                          "--ptp-config", "custom.ini"});
  CHECK(cli.domain == "other");
  CHECK(cli.uri == "mock:///test");
  CHECK(cli.touchpad == Touchpad::Native);
  CHECK(cli.invertScroll && cli.logGestures);
  CHECK(cli.ptpConfig == "custom.ini");
  CHECK(parse({"--mouse"}).touchpad == Touchpad::Mouse);
  CHECK(invalid({"--ptp-native", "--mouse"}));
  CHECK(invalid({"--domain", ""}));
  CHECK(invalid({"--uri", " "}));

  save("[viewer]\ntouchpad=relay\n");
  CHECK(invalid({}));
  save("[viewer]\ntouchpad=synthetic\n");
  CHECK(invalid({}));
  save("[viewer]\ntouchpad=typo\n");
  CHECK(invalid({}));
  CHECK(parse({"--ptp-native"}).touchpad == Touchpad::Native);
}
