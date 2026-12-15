#pragma once

#include "wire.hpp"

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QTimer>

#include <memory>

class QClipboard;
class QTcpSocket;

namespace vqt {

class BridgeClient final : public QObject {
public:
  explicit BridgeClient(QObject *parent = nullptr);

  bool sendGesture(const wire::TouchGesture &gesture);

private:
  void connectToBridge();
  void scheduleReconnect();
  void readAvailable();
  bool processIncoming();
  bool handleMessage(const wire::Message &message);
  bool sendMessage(const wire::Message &message);
  void clipboardChanged();
  void protocolError(wire::FrameError error);

  static QByteArray digestText(const QByteArray &text);
  static QByteArray digestImage(const QImage &image);

  QTcpSocket *socket_ = nullptr;
  QTimer reconnectTimer_;
  QByteArray incoming_;
  QClipboard *clipboard_ = nullptr;
  QByteArray lastReceivedClipboardDigest_;
  bool connectionFailureLogged_ = false;
};

} // namespace vqt
