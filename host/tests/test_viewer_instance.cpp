#include "viewer_instance.hpp"

#include <QCoreApplication>
#include <QLocalSocket>
#include <QUuid>

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  const QString domain = QUuid::createUuid().toString();
  QLocalServer next;
  {
    QLocalServer first, otherDomain, otherUri;
    if (!vqt::claimViewer(first, "mock:///a", domain) ||
        vqt::claimViewer(next, "mock:///a", domain) ||
        !first.waitForNewConnection(1000)) {
      return 1;
    }
    delete first.nextPendingConnection();
    if (!vqt::claimViewer(otherDomain, "mock:///a", domain + "2") ||
        !vqt::claimViewer(otherUri, "mock:///b", domain)) {
      return 2;
    }
  }
  return vqt::claimViewer(next, "mock:///a", domain) ? 0 : 3;
}
