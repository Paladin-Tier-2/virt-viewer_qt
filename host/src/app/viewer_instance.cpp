#include "app/viewer_instance.hpp"

#include <QCryptographicHash>
#include <QLocalSocket>

#include <stdexcept>
#include <unistd.h>

namespace vqt {

namespace {
constexpr int ExistingViewerTimeoutMs = 500;
} // namespace

bool claimViewer(QLocalServer &server, const QString &uri,
                 const QString &domain) {
  const auto key = QCryptographicHash::hash(
      uri.toUtf8() + '\0' + domain.toUtf8(), QCryptographicHash::Sha256);
  const auto name = QStringLiteral("vqt-%1-%2")
                        .arg(getuid())
                        .arg(QString::fromLatin1(key.toHex()));

  // Linux drops the abstract socket even if the viewer crashes. Never unlink
  // a socket after a failed connection: its owner may still be starting.
  server.setSocketOptions(QLocalServer::AbstractNamespaceOption);
  if (server.listen(name)) {
    return true;
  }
  if (server.serverError() != QAbstractSocket::AddressInUseError) {
    throw std::runtime_error(server.errorString().toStdString());
  }
  QLocalSocket peer;
  peer.setSocketOptions(QLocalSocket::AbstractNamespaceOption);
  peer.connectToServer(name);
  if (!peer.waitForConnected(ExistingViewerTimeoutMs)) {
    throw std::runtime_error("Contacting existing viewer: " +
                             peer.errorString().toStdString());
  }
  return false;
}

} // namespace vqt
