#include "app/viewer_instance.hpp"
#include "test_support.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QLocalSocket>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>

#include <memory>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    CHECK(argc == 3);
    QTemporaryDir config;
    CHECK(config.isValid());
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("XDG_CONFIG_HOME", config.path());
    env.insert("LD_LIBRARY_PATH", app.arguments().at(2));
    env.insert("QT_FORCE_STDERR_LOGGING", "1");
    env.insert("QT_LOGGING_RULES", "default.info=true");
    auto launch = [&](const QString &domain, int status) {
        QProcess viewer;
        viewer.setProcessEnvironment(env);
        viewer.start(app.arguments().at(1), {"--uri", "mock:///test", "--domain", domain});
        CHECK(viewer.waitForFinished(5000));
        CHECK(viewer.exitStatus() == QProcess::NormalExit);
        CHECK(viewer.exitCode() == status);
        return viewer.readAllStandardError();
    };

    const QString domain = QUuid::createUuid().toString();
    {
        QLocalServer first, otherDomain, otherUri;
        CHECK(vqt::claimViewer(first, "mock:///test", domain));
        launch(domain, 0);
        CHECK(first.waitForNewConnection(1000));
        delete first.nextPendingConnection();
        CHECK(vqt::claimViewer(otherDomain, "mock:///test", domain + "2"));
        CHECK(vqt::claimViewer(otherUri, "mock:///other", domain));
    }
    QLocalServer next;
    CHECK(vqt::claimViewer(next, "mock:///test", domain));

    // Check that failures reach the GUI event loop and produce a nonzero exit.
    CHECK(launch("missing", 1).contains("Looking up missing: fixture failure"));
    CHECK(launch("5-fail", 1).contains("Starting 5-fail: fixture failure"));
    CHECK(launch("3-fail", 1).contains("Resuming 3-fail: fixture failure"));
    CHECK(launch("1-fail", 1).contains("Opening D-Bus display"));

    // The mock graphics peer closes immediately. Even a failed display
    // negotiation must come after the native geometry exchange.
    QTcpServer ptp;
    CHECK(ptp.listen(QHostAddress::LocalHost));
    QFile settings(config.filePath("touchpad.ini"));
    CHECK(settings.open(QIODevice::WriteOnly));
    CHECK(settings.write("[native]\nport=" + QByteArray::number(ptp.serverPort()) + "\n") > 0);
    settings.close();
    auto nativeLaunch = [&](QByteArray geometry) {
        QProcess viewer;
        viewer.setProcessEnvironment(env);
        viewer.start(app.arguments().at(1), {"--uri", "mock:///test", "--domain", "1",
                                             "--ptp-native", "--ptp-config", settings.fileName()});
        CHECK(ptp.waitForNewConnection(3000));
        std::unique_ptr<QTcpSocket> socket(ptp.nextPendingConnection());
        CHECK(socket->write(geometry) == geometry.size());
        CHECK(socket->waitForBytesWritten(1000));
        CHECK(viewer.waitForFinished(5000));
        CHECK(viewer.exitStatus() == QProcess::NormalExit);
        CHECK(viewer.exitCode() == 1);
        return viewer.readAllStandardError();
    };
    // PTPC v1, 400 x 300 mm at 20 units/mm.
    const auto packet    = QByteArray::fromHex("50545043010090012c011400");
    const auto log       = nativeLaunch(packet);
    const auto connected = log.indexOf("Native QEMU PTP connected");
    CHECK(connected >= 0);
    CHECK(log.indexOf("Opening QEMU display D-Bus connection") > connected);
    const auto rejected = nativeLaunch(QByteArray(12, '\0'));
    CHECK(rejected.contains("Invalid native QEMU PTP configuration handshake"));
    CHECK(!rejected.contains("Opening QEMU display"));
}
