#include "app/launch_options.hpp"
#include "display/refresh_rate.hpp"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QSettings>
#include <cmath>
#include <stdexcept>

namespace vqt {

namespace {
constexpr char DefaultClipboardChannel[] = "org.local.touchpad.0";
} // namespace

LaunchOptions launchOptions(const QStringList &arguments, const QString &path, bool beforeGui) {
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Native Qt display for a QEMU D-Bus console"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption domainOption({QStringLiteral("d"), QStringLiteral("domain")},
                                          QStringLiteral("Libvirt domain name"),
                                          QStringLiteral("name"), QStringLiteral("win10"));
    const QCommandLineOption uriOption({QStringLiteral("u"), QStringLiteral("uri")},
                                       QStringLiteral("Libvirt connection URI"),
                                       QStringLiteral("uri"), QStringLiteral("qemu:///system"));
    const QCommandLineOption invertPtpScrollOption(QStringLiteral("invert-ptp-scroll"),
                                                   QStringLiteral("Reverse PTP scroll direction"));
    const QCommandLineOption logPtpOption(QStringLiteral("log-ptp-gestures"),
                                          QStringLiteral("Log PTP input events"));
    const QCommandLineOption nativePtpOption(QStringLiteral("ptp-native"),
                                             QStringLiteral("Connect to native QEMU usb-ptp"));
    const QCommandLineOption ptpConfigOption(QStringLiteral("ptp-config"),
                                             QStringLiteral("PTP settings INI file"),
                                             QStringLiteral("path"));
    const QCommandLineOption clipboardOption(QStringLiteral("clipboard"),
                                             QStringLiteral("Clipboard transport (dbus, tcp, off)"),
                                             QStringLiteral("mode"));
    const QCommandLineOption noClipboardOption(QStringLiteral("no-clipboard"),
                                               QStringLiteral("Disable clipboard synchronization"));
    parser.addOption(nativePtpOption);
    parser.addOption(ptpConfigOption);
    parser.addOption(invertPtpScrollOption);
    parser.addOption(logPtpOption);
    parser.addOption(clipboardOption);
    parser.addOption(noClipboardOption);
    parser.addOption(domainOption);
    parser.addOption(uriOption);
    const QCommandLineOption mouseOption(QStringLiteral("mouse"),
                                         QStringLiteral("Use standard mouse input"));
    parser.addOption(mouseOption);
    const QCommandLineOption mouseScrollGainOption(
        QStringLiteral("mouse-scroll-gain"), QStringLiteral("Mouse wheel sensitivity (0.1 to 10)"),
        QStringLiteral("gain"), QStringLiteral("1.0"));
    parser.addOption(mouseScrollGainOption);
    if (beforeGui) {
        // Qt consumes its single-dash switches later. Don't parse -display as
        // "-d isplay" or the h in -platformtheme as a help request.
        auto args = arguments;
        for (auto &arg : args) {
            if (arg == "--") break;
            if (arg.size() <= 2 || !arg.startsWith('-') || arg.startsWith("--")) continue;
            if (arg.startsWith("-u") ||
                (arg.startsWith("-d") && arg != "-display" && arg != "-device" && arg != "-dograb"))
                continue;
            arg.prepend('-');
        }
        parser.parse(args);
        if (parser.isSet("help") || parser.isSet("help-all") || parser.isSet("version")) return {};
    } else {
        parser.process(arguments);
    }
    const auto refresh = qgetenv("VQT_REFRESH_HZ").trimmed();
    if (!refresh.isEmpty() && refresh != "auto" && !refreshMilliHz(refresh, 0))
        throw std::invalid_argument("VQT_REFRESH_HZ must be auto or a supported rate (60-240 Hz)");

    const QFileInfo file(path);
    if (file.exists() && (!file.isFile() || !file.isReadable())) {
        throw std::invalid_argument("Cannot read " + path.toStdString());
    }
    QSettings settings(path, QSettings::IniFormat);
    auto value = [&](const QCommandLineOption &option, const QString &key) {
        return parser.isSet(option) ? parser.value(option)
                                    : settings.value(key, parser.value(option)).toString();
    };
    LaunchOptions result;
    result.domain          = value(domainOption, "viewer/domain");
    result.uri             = value(uriOption, "viewer/uri");
    result.requestedGpu    = settings.value("viewer/gpu").toByteArray().trimmed().toLower();
    if (settings.contains("viewer/gpu") && result.requestedGpu != "amd" &&
        result.requestedGpu != "nvidia")
        throw std::invalid_argument("viewer/gpu must be amd or nvidia");
    if (beforeGui) return result;
    result.ptpConfig       = parser.value(ptpConfigOption);
    result.invertScroll    = parser.isSet(invertPtpScrollOption);
    result.logGestures     = parser.isSet(logPtpOption);
    bool validGain         = false;
    result.mouseScrollGain = value(mouseScrollGainOption, "mouse/scroll_gain").toDouble(&validGain);
    if (!validGain || !std::isfinite(result.mouseScrollGain) || result.mouseScrollGain < 0.1 ||
        result.mouseScrollGain > 10.0) {
        throw std::invalid_argument("mouse/scroll_gain must be between 0.1 and 10");
    }

    if (parser.isSet(clipboardOption) && parser.isSet(noClipboardOption)) {
        throw std::invalid_argument("Choose either --clipboard or --no-clipboard");
    }
    if (parser.isSet(noClipboardOption)) {
        result.clipboard = ClipboardMode::Off;
    } else {
        const QString mode = parser.isSet(clipboardOption)
                                 ? parser.value(clipboardOption)
                                 : settings.value("clipboard/mode", "dbus").toString();
        if (mode == "dbus") {
            result.clipboard = ClipboardMode::Dbus;
        } else if (mode == "tcp") {
            result.clipboard = ClipboardMode::Tcp;
        } else if (mode == "off") {
            result.clipboard = ClipboardMode::Off;
        } else {
            throw std::invalid_argument("clipboard/mode must be dbus, tcp, or off");
        }
    }
    result.clipboardChannel =
        settings.value("clipboard/channel", DefaultClipboardChannel).toString();
    if (result.clipboard == ClipboardMode::Dbus &&
        (result.clipboardChannel.trimmed().isEmpty() ||
         result.clipboardChannel.contains(QChar::Null))) {
        throw std::invalid_argument("clipboard/channel must be a non-empty channel name");
    }

    struct Backend {
        const QCommandLineOption &option;
        const char *name;
        Touchpad type;
    };

    const Backend backends[] = {
        {mouseOption, "mouse", Touchpad::Mouse},
        {nativePtpOption, "native", Touchpad::Native},
    };
    const auto saved          = settings.value("viewer/touchpad", "mouse").toString();
    const Backend *cli        = nullptr;
    const Backend *configured = nullptr;
    for (const auto &backend : backends) {
        if (parser.isSet(backend.option)) {
            if (cli) {
                throw std::invalid_argument("Choose either --mouse or --ptp-native");
            }
            cli = &backend;
        }
        if (saved == backend.name) {
            configured = &backend;
        }
    }
    const auto *selected = cli ? cli : configured;
    if (!selected) {
        throw std::invalid_argument("viewer/touchpad must be mouse or native");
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
