#include "test_support.hpp"
#include "viewer_instance.hpp"

#include <QCoreApplication>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QUuid>

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  CHECK(argc == 3);
  QTemporaryDir config;
  CHECK(config.isValid());
  auto env = QProcessEnvironment::systemEnvironment();
  env.insert("QT_QPA_PLATFORM", "offscreen");
  env.insert("XDG_CONFIG_HOME", config.path());
  env.insert("LD_LIBRARY_PATH", app.arguments().at(2));
  auto launch = [&](const QString &domain, int status) {
    QProcess viewer;
    viewer.setProcessEnvironment(env);
    viewer.start(app.arguments().at(1),
                 {"--uri", "mock:///test", "--domain", domain});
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
}
