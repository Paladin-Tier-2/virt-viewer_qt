#include "app/launch_options.hpp"
#include "display/refresh_rate.hpp"
#include "test_support.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

using vqt::ClipboardMode;
using vqt::Touchpad;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path = dir.filePath("viewer.ini");
    auto parse      = [&](QStringList args = {}) {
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

    CHECK(vqt::refreshMilliHz({}, 239.91) == 239910);
    CHECK(vqt::refreshMilliHz("  ", 59.94) == 59940);
    CHECK(vqt::refreshMilliHz("auto", 144) == 144000);
    CHECK(vqt::refreshMilliHz("auto", 240.02) == 240020);
    CHECK(!vqt::refreshMilliHz("auto", 0));
    CHECK(!vqt::refreshMilliHz({}, 0));
    CHECK(!vqt::refreshMilliHz({}, 360));
    CHECK(vqt::refreshMilliHz("120", 240) == 120000);
    CHECK(vqt::refreshMilliHz("240", 0) == 240000);
    for (auto bad : {"0", "-1", "nan", "wrong", "30", "241"}) {
        qputenv("VQT_REFRESH_HZ", bad);
        CHECK(invalid({}));
    }
    qunsetenv("VQT_REFRESH_HZ");
    const auto defaults = parse();
    CHECK(defaults.domain == "win10");
    CHECK(defaults.uri == "qemu:///system");
    CHECK(defaults.touchpad == Touchpad::Mouse);
    CHECK(defaults.clipboard == ClipboardMode::Dbus);
    CHECK(defaults.clipboardChannel == "org.local.touchpad.0");
    CHECK(defaults.mouseScrollGain == 1.0);
    CHECK(defaults.requestedGpu.isEmpty());
    for (const auto &args :
         {QStringList{"-dlab", "-uqemu:///session"}, QStringList{"-d=lab", "-u=qemu:///session"}}) {
        const auto target = vqt::launchOptions(QStringList{"viewer"} + args, path, true);
        CHECK(target.domain == parse(args).domain && target.uri == parse(args).uri);
        CHECK(target.domain == "lab" && target.uri == "qemu:///session");
    }
    CHECK(vqt::launchOptions({"viewer", "-display", ":0", "-platformtheme", "kde"}, path, true)
              .domain == defaults.domain);
    for (const auto *name : {"amd", "nvidia"}) {
        save(QByteArray("[viewer]\ngpu=") + name + "\n");
        CHECK(parse().requestedGpu == name);
        const auto target = vqt::launchOptions(
            {"viewer", "-display", ":0", "-platformtheme", "kde", "--domain", "lab"}, path, true);
        CHECK(target.domain == "lab" && target.requestedGpu == name);
    }
    for (const auto *name : {"", "auto", "amd,nvidia"}) {
        save(QByteArray("[viewer]\ngpu=") + name + "\n");
        CHECK(invalid({}));
    }
    for (const auto *flag : {"--help", "--version"}) {
        const auto target = vqt::launchOptions({"viewer", flag}, path, true);
        CHECK(target.domain.isEmpty() && target.requestedGpu.isEmpty());
    }

    save("[viewer]\nuri=test:///default\ndomain=demo\ntouchpad=native\n"
         "[mouse]\nscroll_gain=0.5\n");
    const auto saved = parse();
    CHECK(saved.domain == "demo");
    CHECK(saved.uri == "test:///default");
    CHECK(saved.touchpad == Touchpad::Native);
    CHECK(saved.mouseScrollGain == 0.5);
    CHECK(parse({"--mouse-scroll-gain", "2.5"}).mouseScrollGain == 2.5);
    CHECK(parse({"--mouse-scroll-gain", "0.1"}).mouseScrollGain == 0.1);
    CHECK(parse({"--mouse-scroll-gain", "10"}).mouseScrollGain == 10.0);
    for (const auto *gain : {"0", "-1", "11", "nan", "inf", "invalid"}) {
        CHECK(invalid({"--mouse-scroll-gain", QString::fromLatin1(gain)}));
    }
    save("[mouse]\nscroll_gain=invalid\n");
    CHECK(invalid({}));
    CHECK(parse({"--mouse-scroll-gain", "1"}).mouseScrollGain == 1.0);
    save("[viewer]\nuri=test:///default\ndomain=demo\ntouchpad=native\n"
         "[mouse]\nscroll_gain=0.5\n");

    const auto cli =
        parse({"-d", "other", "-u", "mock:///test", "--ptp-native", "--invert-ptp-scroll",
               "--log-ptp-gestures", "--ptp-config", "custom.ini"});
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

    save("[clipboard]\nmode=tcp\nchannel=org.example.clip.0\n");
    const auto clipTcp = parse();
    CHECK(clipTcp.clipboard == ClipboardMode::Tcp);
    CHECK(clipTcp.clipboardChannel == "org.example.clip.0");
    CHECK(parse({"--clipboard", "dbus"}).clipboard == ClipboardMode::Dbus);
    CHECK(parse({"--clipboard", "off"}).clipboard == ClipboardMode::Off);
    CHECK(parse({"--no-clipboard"}).clipboard == ClipboardMode::Off);
    CHECK(invalid({"--clipboard", "tcp", "--no-clipboard"}));
    CHECK(invalid({"--clipboard", "bogus"}));

    save("[clipboard]\nmode=off\n");
    CHECK(parse().clipboard == ClipboardMode::Off);
    save("[clipboard]\nmode=invalid\n");
    CHECK(invalid({}));
    CHECK(parse({"--no-clipboard"}).clipboard == ClipboardMode::Off);
    save("[clipboard]\nmode=dbus\nchannel=   \n");
    CHECK(invalid({}));
    CHECK(parse({"--clipboard", "tcp"}).clipboard == ClipboardMode::Tcp);
}
