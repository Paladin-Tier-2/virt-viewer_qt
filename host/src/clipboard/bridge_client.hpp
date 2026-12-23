#pragma once

#include "clipboard/wire.hpp"
#include "unique_fd.hpp"

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QTimer>

#include <memory>

class QClipboard;
class QIODevice;
class QLocalSocket;
class QTcpSocket;

namespace vqt {

class BridgeClient final : public QObject {
  public:
    static std::unique_ptr<BridgeClient> fromFd(UniqueFd fd, QObject *parent = nullptr);
    static std::unique_ptr<BridgeClient> connectTcp(QObject *parent = nullptr);
    ~BridgeClient() override;

  private:
    explicit BridgeClient(QObject *parent);

    void attachClipboard();
    bool isConnected() const;
    void abortTransport();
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

    QIODevice *transport_      = nullptr;
    QLocalSocket *localSocket_ = nullptr;
    QTcpSocket *tcpSocket_     = nullptr;
    QTimer reconnectTimer_;
    QByteArray incoming_;
    QClipboard *clipboard_ = nullptr;
    QByteArray lastReceivedClipboardDigest_;
    bool connectionFailureLogged_ = false;
};

} // namespace vqt
