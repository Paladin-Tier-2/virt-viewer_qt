#include "clipboard/bridge_client.hpp"

#include <QDebug>
#include <QHostAddress>
#include <QLocalSocket>
#include <QPointer>
#include <QTcpSocket>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

namespace vqt {
namespace {

constexpr quint16 BridgePort         = 47291;
constexpr int ReconnectIntervalMs    = 1000;
constexpr int GuestFetchTimeoutMs    = 3000;
constexpr qsizetype ReadChunkSize    = 64 * 1024;
constexpr qsizetype MaximumFrameSize = static_cast<qsizetype>(wire::MaxFrameSize);
constexpr qint64 MaximumQueuedBytes  = 32LL * 1024LL * 1024LL;

bool debugEnabled() {
    static const bool enabled = qEnvironmentVariableIsSet("VQT_CLIPBOARD_DEBUG");
    return enabled;
}

} // namespace

BridgeClient::BridgeClient(std::unique_ptr<HostClipboard> host, QObject *parent)
    : QObject(parent), host_(host ? std::move(host) : createHostClipboard(this)) {
    if (host_ && host_->parent() == nullptr) {
        host_->setParent(this);
    }
}

BridgeClient::~BridgeClient() {
    destroying_ = true;
    if (localSocket_ != nullptr) {
        localSocket_->disconnect(this);
    }
    if (tcpSocket_ != nullptr) {
        tcpSocket_->disconnect(this);
    }
    clearGuestOfferState(true);
    host_.reset();
}

std::unique_ptr<BridgeClient> BridgeClient::fromFd(UniqueFd fd, QObject *parent,
                                                   std::unique_ptr<HostClipboard> host) {
    if (!fd) {
        return nullptr;
    }

    std::unique_ptr<BridgeClient> client(new BridgeClient(std::move(host), parent));
    auto *raw         = client.get();
    raw->localSocket_ = new QLocalSocket(raw);
    raw->localSocket_->setReadBufferSize(MaximumFrameSize);
    if (!raw->localSocket_->setSocketDescriptor(fd.get(), QLocalSocket::ConnectedState,
                                                QIODevice::ReadWrite)) {
        qWarning() << "Could not adopt QEMU D-Bus clipboard chardev:"
                   << raw->localSocket_->errorString();
        return nullptr;
    }
    (void)fd.release();
    raw->transport_ = raw->localSocket_;

    connect(raw->localSocket_, &QLocalSocket::readyRead, raw, [raw] { raw->readAvailable(); });
    connect(raw->localSocket_, &QLocalSocket::disconnected, raw, [raw] {
        raw->onTransportDisconnected();
        qInfo() << "Disconnected from QEMU D-Bus clipboard chardev";
    });
    connect(raw->localSocket_, &QLocalSocket::errorOccurred, raw,
            [raw](QLocalSocket::LocalSocketError error) {
        if (error != QLocalSocket::PeerClosedError && !raw->connectionFailureLogged_) {
            qWarning() << "QEMU D-Bus clipboard chardev error:" << raw->localSocket_->errorString();
            raw->connectionFailureLogged_ = true;
        }
    });
    raw->attachClipboard();
    raw->onTransportConnected();
    qInfo() << "Connected to QEMU D-Bus clipboard chardev";
    return client;
}

std::unique_ptr<BridgeClient> BridgeClient::connectTcp(QObject *parent,
                                                       std::unique_ptr<HostClipboard> host) {
    std::unique_ptr<BridgeClient> client(new BridgeClient(std::move(host), parent));
    auto *raw       = client.get();
    raw->tcpSocket_ = new QTcpSocket(raw);
    raw->transport_ = raw->tcpSocket_;
    raw->tcpSocket_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    raw->tcpSocket_->setReadBufferSize(MaximumFrameSize);
    raw->reconnectTimer_.setSingleShot(true);
    raw->reconnectTimer_.setInterval(ReconnectIntervalMs);

    connect(&raw->reconnectTimer_, &QTimer::timeout, raw, [raw] { raw->connectToBridge(); });
    connect(raw->tcpSocket_, &QTcpSocket::connected, raw, [raw] {
        raw->connectionFailureLogged_ = false;
        raw->onTransportConnected();
        qInfo() << "Connected to virtio-serial bridge on port" << BridgePort;
    });
    connect(raw->tcpSocket_, &QTcpSocket::readyRead, raw, [raw] { raw->readAvailable(); });
    connect(raw->tcpSocket_, &QTcpSocket::disconnected, raw, [raw] {
        raw->onTransportDisconnected();
        raw->scheduleReconnect();
    });
    connect(raw->tcpSocket_, &QTcpSocket::errorOccurred, raw,
            [raw](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError && !raw->connectionFailureLogged_) {
            qWarning() << "Virtio-serial bridge connection failed:"
                       << raw->tcpSocket_->errorString();
            raw->connectionFailureLogged_ = true;
        }
        if (raw->tcpSocket_->state() == QAbstractSocket::UnconnectedState) {
            raw->scheduleReconnect();
        }
    });
    raw->attachClipboard();
    raw->connectToBridge();
    return client;
}

void BridgeClient::attachClipboard() {
    if (!host_) {
        return;
    }
    HostClipboard::Callbacks callbacks;
    callbacks.onSelectionChanged = [this](std::uint8_t formats) {
        handleHostSelectionChanged(formats);
    };
    callbacks.onTransferRequest = [this](std::uint64_t transferId, std::uint8_t format) {
        handleHostTransferRequest(transferId, format);
    };
    callbacks.onOfferCancelled = [this] { handleHostOfferCancelled(); };
    host_->start(std::move(callbacks));
}

void BridgeClient::onTransportConnected() {
    incoming_.clear();
    peerLazy_ = false;
    peerFormats_ = wire::LegacyFormats;
    clearGuestOfferState(true);
    sendMessage(wire::ClipboardCaps{wire::Features, false});
}

void BridgeClient::onTransportDisconnected() {
    incoming_.clear();
    peerLazy_ = false;
    peerFormats_ = wire::LegacyFormats;
    invalidateHostSelection();
    const bool hadGuestOffer = hasGuestOffer_;
    clearGuestOfferState(true);
    if (hadGuestOffer && host_ && host_->supportsLazyOffer()) {
        host_->setOffer(0);
    }
}

bool BridgeClient::isConnected() const {
    if (localSocket_ != nullptr) {
        return localSocket_->state() == QLocalSocket::ConnectedState;
    }
    if (tcpSocket_ != nullptr) {
        return tcpSocket_->state() == QAbstractSocket::ConnectedState;
    }
    return false;
}

void BridgeClient::abortTransport() {
    if (localSocket_ != nullptr) {
        localSocket_->abort();
        return;
    }
    if (tcpSocket_ != nullptr) {
        tcpSocket_->abort();
        scheduleReconnect();
    }
}

void BridgeClient::connectToBridge() {
    if (tcpSocket_ == nullptr || tcpSocket_->state() != QAbstractSocket::UnconnectedState) {
        return;
    }
    tcpSocket_->connectToHost(QHostAddress::LocalHost, BridgePort);
}

void BridgeClient::scheduleReconnect() {
    if (tcpSocket_ != nullptr && !reconnectTimer_.isActive()) {
        reconnectTimer_.start();
    }
}

bool BridgeClient::sendMessage(const wire::Message &message) {
    if (destroying_ || !isConnected() || transport_ == nullptr) {
        return false;
    }

    const auto encoded = wire::encodeFrame(message);
    if (const auto *error = std::get_if<wire::FrameError>(&encoded)) {
        qWarning() << "Could not encode bridge message; error" << static_cast<int>(*error);
        return false;
    }

    const auto &bytes = std::get<wire::Bytes>(encoded);
    if (transport_->bytesToWrite() + static_cast<qint64>(bytes.size()) > MaximumQueuedBytes) {
        qWarning() << "Bridge write queue exceeded its limit;"
                   << (tcpSocket_ ? "reconnecting" : "disconnecting");
        abortTransport();
        return false;
    }

    const qint64 written = transport_->write(reinterpret_cast<const char *>(bytes.data()),
                                             static_cast<qint64>(bytes.size()));
    if (written != static_cast<qint64>(bytes.size())) {
        qWarning() << "Could not queue a complete bridge frame:" << transport_->errorString();
        abortTransport();
        return false;
    }
    return true;
}

void BridgeClient::readAvailable() {
    while (transport_ != nullptr && transport_->bytesAvailable() > 0) {
        const QByteArray chunk = transport_->read(ReadChunkSize);
        if (chunk.isEmpty()) {
            return;
        }
        incoming_.append(chunk);
        if (!processIncoming()) {
            return;
        }
    }
}

bool BridgeClient::processIncoming() {
    while (!incoming_.isEmpty()) {
        const auto *data = reinterpret_cast<const std::uint8_t *>(incoming_.constData());
        const std::span<const std::uint8_t> bytes(data, static_cast<std::size_t>(incoming_.size()));
        const auto decoded = wire::decodeFrame(bytes);
        if (const auto *error = std::get_if<wire::FrameError>(&decoded)) {
            if (*error == wire::FrameError::NeedMoreData) {
                if (incoming_.size() > MaximumFrameSize) {
                    protocolError(wire::FrameError::PayloadTooLarge);
                    return false;
                }
                return true;
            }
            protocolError(*error);
            return false;
        }

        const auto &frame = std::get<wire::DecodedFrame>(decoded);
        if (!handleMessage(frame.message)) {
            incoming_.clear();
            abortTransport();
            return false;
        }
        incoming_.remove(0, static_cast<qsizetype>(frame.bytesConsumed));
    }
    return true;
}

bool BridgeClient::handleMessage(const wire::Message &message) {
    if (!host_) {
        return true;
    }

    if (const auto *caps = std::get_if<wire::ClipboardCaps>(&message)) {
        peerLazy_ = (caps->features & wire::FeatureLazy) != 0;
        peerFormats_ = peerLazy_ && (caps->features & wire::FeatureHtml) != 0 ? wire::FormatMask
                                                                              : wire::LegacyFormats;
        if (debugEnabled()) {
            qInfo() << "clipboard: negotiated lazy=" << peerLazy_ << "ack=" << caps->ack;
        }
        if (!caps->ack) {
            const bool hadGuestOffer = hasGuestOffer_;
            if (hasHostOffer_) {
                invalidateHostSelection();
            }
            clearGuestOfferState(true);
            if (hadGuestOffer && host_->supportsLazyOffer()) {
                host_->setOffer(0);
            }
            sendMessage(wire::ClipboardCaps{wire::Features, true});
        }
        return true;
    }

    if (const auto *text = std::get_if<wire::ClipboardTextUtf8>(&message)) {
        invalidateHostSelection();
        clearGuestOfferState(true);
        const std::span<const std::uint8_t> bytes(
            reinterpret_cast<const std::uint8_t *>(text->text.data()), text->text.size());
        host_->setData(wire::FormatText, bytes);
        return true;
    }

    if (const auto *image = std::get_if<wire::ClipboardImagePng>(&message)) {
        if (!validPngPayload(image->png)) {
            qWarning() << "Guest clipboard PNG failed header or dimension validation";
            return true;
        }
        invalidateHostSelection();
        clearGuestOfferState(true);
        host_->setData(wire::FormatImagePng, image->png);
        return true;
    }

    if (const auto *offer = std::get_if<wire::ClipboardOffer>(&message)) {
        peerLazy_ = true;
        clearGuestOfferState(true);
        const std::uint8_t formats = offer->formats & peerFormats_;
        if (formats == 0) {
            if (host_->supportsLazyOffer()) {
                host_->setOffer(0);
            }
            return true;
        }
        invalidateHostSelection();
        hasGuestOffer_   = true;
        guestGeneration_ = offer->generation;
        guestFormats_    = formats;
        if (debugEnabled()) {
            qInfo() << "clipboard: guest offer gen=" << offer->generation
                    << "formats=" << offer->formats;
        }
        if (host_->supportsLazyOffer()) {
            host_->setOffer(formats);
            return true;
        }

        const std::uint8_t format = (formats & wire::FormatImagePng) != 0 ? wire::FormatImagePng
                                    : (formats & wire::FormatText) != 0   ? wire::FormatText
                                                                          : wire::FormatHtml;
        PendingGuestFetch fetch;
        fetch.format       = format;
        fetch.deliverEager = true;
        fetch.timeout      = std::make_unique<QTimer>();
        fetch.timeout->setSingleShot(true);
        fetch.timeout->setInterval(GuestFetchTimeoutMs);
        const std::uint32_t gen = offer->generation;
        connect(fetch.timeout.get(), &QTimer::timeout, this,
                [this, gen, format] { expireGuestFetch(gen, format); });
        fetch.timeout->start();
        guestFetches_.push_back(std::move(fetch));
        if (!sendMessage(wire::ClipboardRequest{gen, format})) {
            guestFetches_.pop_back();
        }
        return true;
    }

    if (const auto *request = std::get_if<wire::ClipboardRequest>(&message)) {
        peerLazy_                      = true;
        const std::uint32_t generation = request->generation;
        const std::uint8_t format      = request->format;
        if (!hasHostOffer_ || generation != hostGeneration_ ||
            (hostFormats_ & peerFormats_ & format) == 0) {
            sendMessage(wire::ClipboardData{generation, format, wire::DataStatus::Unavailable, {}});
            return true;
        }
        QPointer<BridgeClient> guard(this);
        host_->readSelection(
            format, [guard, generation, format](std::optional<std::vector<std::uint8_t>> data) {
            if (!guard || guard->destroying_ || (guard->peerFormats_ & format) == 0) {
                return;
            }
            if (!data || !guard->hasHostOffer_ || generation != guard->hostGeneration_) {
                guard->sendMessage(
                    wire::ClipboardData{generation, format, wire::DataStatus::Unavailable, {}});
                return;
            }
            guard->sendMessage(
                wire::ClipboardData{generation, format, wire::DataStatus::Ok, std::move(*data)});
        });
        return true;
    }

    if (const auto *data = std::get_if<wire::ClipboardData>(&message)) {
        if (!hasGuestOffer_ || data->generation != guestGeneration_) {
            return true;
        }
        auto it =
            std::find_if(guestFetches_.begin(), guestFetches_.end(),
                         [&](const PendingGuestFetch &f) { return f.format == data->format; });
        if (it == guestFetches_.end()) {
            return true;
        }
        const bool deliverEager = it->deliverEager;
        auto transferIds        = std::move(it->transferIds);
        guestFetches_.erase(it);

        const bool usable =
            data->status == wire::DataStatus::Ok &&
            (data->format != wire::FormatImagePng || validPngPayload(data->payload));
        if (!usable) {
            for (std::uint64_t id : transferIds) {
                host_->cancelTransfer(id);
            }
            return true;
        }

        if (deliverEager) {
            host_->setData(data->format, data->payload);
            return true;
        }
        cachedGuestData_[data->format] = data->payload;
        for (std::uint64_t id : transferIds) {
            host_->completeTransfer(id, data->payload);
        }
        return true;
    }

    return false;
}

void BridgeClient::handleHostSelectionChanged(std::uint8_t formats) {
    if (destroying_) {
        return;
    }
    clearGuestOfferState(true);
    formats &= peerFormats_;
    hasHostOffer_ = formats != 0;
    ++hostGeneration_;
    hostFormats_ = formats;
    ++hostReadSeq_;

    if (!isConnected()) {
        return;
    }
    if (peerLazy_) {
        sendMessage(wire::ClipboardOffer{hostGeneration_, formats});
        return;
    }

    if (formats == 0) {
        return;
    }
    const std::uint8_t format =
        (formats & wire::FormatImagePng) != 0 ? wire::FormatImagePng : wire::FormatText;
    const std::uint64_t seq = hostReadSeq_;
    QPointer<BridgeClient> guard(this);
    host_->readSelection(format,
                         [guard, seq, format](std::optional<std::vector<std::uint8_t>> data) {
        if (!guard || guard->destroying_ || seq != guard->hostReadSeq_ || !data || data->empty()) {
            return;
        }
        if (format == wire::FormatImagePng) {
            guard->sendMessage(wire::ClipboardImagePng{std::move(*data)});
            return;
        }
        guard->sendMessage(wire::ClipboardTextUtf8{
            std::string(reinterpret_cast<const char *>(data->data()), data->size())});
    });
}

void BridgeClient::handleHostTransferRequest(std::uint64_t transferId, std::uint8_t format) {
    if (destroying_ || !host_) {
        return;
    }
    if (const auto it = cachedGuestData_.find(format); it != cachedGuestData_.end()) {
        host_->completeTransfer(transferId, it->second);
        return;
    }
    if (!hasGuestOffer_ || (guestFormats_ & format) == 0 || !isConnected()) {
        host_->cancelTransfer(transferId);
        return;
    }

    for (auto &fetch : guestFetches_) {
        if (fetch.format == format) {
            fetch.transferIds.push_back(transferId);
            return;
        }
    }

    PendingGuestFetch fetch;
    fetch.format       = format;
    fetch.deliverEager = false;
    fetch.transferIds.push_back(transferId);
    fetch.timeout = std::make_unique<QTimer>();
    fetch.timeout->setSingleShot(true);
    fetch.timeout->setInterval(GuestFetchTimeoutMs);
    const std::uint32_t gen = guestGeneration_;
    connect(fetch.timeout.get(), &QTimer::timeout, this,
            [this, gen, format] { expireGuestFetch(gen, format); });
    fetch.timeout->start();
    guestFetches_.push_back(std::move(fetch));

    if (!sendMessage(wire::ClipboardRequest{gen, format})) {
        guestFetches_.pop_back();
        host_->cancelTransfer(transferId);
    }
}

void BridgeClient::handleHostOfferCancelled() {
    if (destroying_) {
        return;
    }
    clearGuestOfferState(true);
}

void BridgeClient::invalidateHostSelection() {
    hasHostOffer_ = false;
    hostFormats_  = 0;
    ++hostGeneration_;
    ++hostReadSeq_;
}

void BridgeClient::clearGuestOfferState(bool cancelTransfers) {
    auto fetches = std::move(guestFetches_);
    guestFetches_.clear();
    hasGuestOffer_   = false;
    guestGeneration_ = 0;
    guestFormats_    = 0;
    cachedGuestData_.clear();

    if (cancelTransfers && host_) {
        for (const auto &fetch : fetches) {
            for (std::uint64_t id : fetch.transferIds) {
                host_->cancelTransfer(id);
            }
        }
    }
}

void BridgeClient::expireGuestFetch(std::uint32_t generation, std::uint8_t format) {
    if (destroying_ || !hasGuestOffer_ || generation != guestGeneration_) {
        return;
    }
    auto it = std::find_if(guestFetches_.begin(), guestFetches_.end(),
                           [&](const PendingGuestFetch &f) { return f.format == format; });
    if (it == guestFetches_.end()) {
        return;
    }
    auto transferIds = std::move(it->transferIds);
    guestFetches_.erase(it);
    if (host_) {
        for (std::uint64_t id : transferIds) {
            host_->cancelTransfer(id);
        }
    }
}

void BridgeClient::protocolError(wire::FrameError error) {
    qWarning() << "Invalid guest bridge frame; error" << static_cast<int>(error)
               << (tcpSocket_ ? "- reconnecting" : "- disconnecting");
    incoming_.clear();
    abortTransport();
}

} // namespace vqt
