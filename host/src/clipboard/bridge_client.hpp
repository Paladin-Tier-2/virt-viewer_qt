#pragma once

#include "clipboard/host_clipboard.hpp"
#include "clipboard/wire.hpp"
#include "unique_fd.hpp"

#include <QByteArray>
#include <QObject>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class QIODevice;
class QLocalSocket;
class QTcpSocket;

namespace vqt {

class BridgeClient final : public QObject {
  public:
    static std::unique_ptr<BridgeClient> fromFd(UniqueFd fd, QObject *parent = nullptr,
                                                std::unique_ptr<HostClipboard> host = nullptr);
    static std::unique_ptr<BridgeClient> connectTcp(QObject *parent                     = nullptr,
                                                    std::unique_ptr<HostClipboard> host = nullptr);
    ~BridgeClient() override;

  private:
    struct PendingGuestFetch {
        std::uint8_t format = 0;
        bool deliverEager   = false;
        std::vector<std::uint64_t> transferIds;
        std::unique_ptr<QTimer> timeout;
    };

    BridgeClient(std::unique_ptr<HostClipboard> host, QObject *parent);

    void attachClipboard();
    void onTransportConnected();
    void onTransportDisconnected();
    bool isConnected() const;
    void abortTransport();
    void connectToBridge();
    void scheduleReconnect();
    void readAvailable();
    bool processIncoming();
    bool handleMessage(const wire::Message &message);
    bool sendMessage(const wire::Message &message);
    void handleHostSelectionChanged(std::uint8_t formats);
    void handleHostTransferRequest(std::uint64_t transferId, std::uint8_t format);
    void handleHostOfferCancelled();
    void invalidateHostSelection();
    void clearGuestOfferState(bool cancelTransfers);
    void expireGuestFetch(std::uint32_t generation, std::uint8_t format);
    void protocolError(wire::FrameError error);

    QIODevice *transport_      = nullptr;
    QLocalSocket *localSocket_ = nullptr;
    QTcpSocket *tcpSocket_     = nullptr;
    QTimer reconnectTimer_;
    QByteArray incoming_;
    bool connectionFailureLogged_ = false;
    bool peerLazy_                = false;
    bool destroying_              = false;

    bool hasHostOffer_            = false;
    std::uint32_t hostGeneration_ = 0;
    std::uint8_t hostFormats_     = 0;
    std::uint64_t hostReadSeq_    = 0;

    bool hasGuestOffer_            = false;
    std::uint32_t guestGeneration_ = 0;
    std::uint8_t guestFormats_     = 0;
    std::vector<PendingGuestFetch> guestFetches_;
    std::optional<std::vector<std::uint8_t>> cachedGuestText_;
    std::optional<std::vector<std::uint8_t>> cachedGuestPng_;

    // Declared last so host_ tears down before BridgeClient state members.
    std::unique_ptr<HostClipboard> host_;
};

} // namespace vqt
