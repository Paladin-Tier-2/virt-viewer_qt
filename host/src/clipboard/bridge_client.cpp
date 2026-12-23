#include "clipboard/bridge_client.hpp"

#include <QBuffer>
#include <QByteArrayView>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDebug>
#include <QGuiApplication>
#include <QHostAddress>
#include <QImage>
#include <QImageReader>
#include <QLocalSocket>
#include <QMimeData>
#include <QTcpSocket>

#include <cstdint>
#include <span>
#include <variant>

namespace vqt {
namespace {

constexpr quint16 BridgePort         = 47291;
constexpr int ReconnectIntervalMs    = 1000;
constexpr qsizetype ReadChunkSize    = 64 * 1024;
constexpr qsizetype MaximumFrameSize = static_cast<qsizetype>(wire::HeaderSize + wire::MaxPngBytes);
constexpr qint64 MaximumQueuedBytes  = 32LL * 1024LL * 1024LL;

bool imageWithinLimit(const QSize &size) {
    return size.width() > 0 && size.height() > 0 &&
           static_cast<std::uint64_t>(size.width()) * static_cast<std::uint64_t>(size.height()) <=
               wire::MaxImagePixels;
}

void addU32(QCryptographicHash &hash, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        const char byte = static_cast<char>(value >> shift);
        hash.addData(QByteArrayView(&byte, 1));
    }
}

void addImageDimensions(QCryptographicHash &hash, int width, int height) {
    addU32(hash, static_cast<std::uint32_t>(width));
    addU32(hash, static_cast<std::uint32_t>(height));
}

} // namespace

BridgeClient::BridgeClient(QObject *parent)
    : QObject(parent), clipboard_(QGuiApplication::clipboard()) {}

BridgeClient::~BridgeClient() {
    if (clipboard_ != nullptr) {
        clipboard_->disconnect(this);
    }
    if (localSocket_ != nullptr) {
        localSocket_->disconnect(this);
    }
    if (tcpSocket_ != nullptr) {
        tcpSocket_->disconnect(this);
    }
}

std::unique_ptr<BridgeClient> BridgeClient::fromFd(UniqueFd fd, QObject *parent) {
    if (!fd) {
        return nullptr;
    }

    std::unique_ptr<BridgeClient> client(new BridgeClient(parent));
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
        raw->incoming_.clear();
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
    qInfo() << "Connected to QEMU D-Bus clipboard chardev";
    return client;
}

std::unique_ptr<BridgeClient> BridgeClient::connectTcp(QObject *parent) {
    std::unique_ptr<BridgeClient> client(new BridgeClient(parent));
    auto *raw       = client.get();
    raw->tcpSocket_ = new QTcpSocket(raw);
    raw->transport_ = raw->tcpSocket_;
    raw->tcpSocket_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    raw->tcpSocket_->setReadBufferSize(MaximumFrameSize);
    raw->reconnectTimer_.setSingleShot(true);
    raw->reconnectTimer_.setInterval(ReconnectIntervalMs);

    connect(&raw->reconnectTimer_, &QTimer::timeout, raw, [raw] { raw->connectToBridge(); });
    connect(raw->tcpSocket_, &QTcpSocket::connected, raw, [raw] {
        raw->incoming_.clear();
        raw->connectionFailureLogged_ = false;
        qInfo() << "Connected to virtio-serial bridge on port" << BridgePort;
    });
    connect(raw->tcpSocket_, &QTcpSocket::readyRead, raw, [raw] { raw->readAvailable(); });
    connect(raw->tcpSocket_, &QTcpSocket::disconnected, raw, [raw] {
        raw->incoming_.clear();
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
    if (clipboard_ != nullptr) {
        connect(clipboard_, &QClipboard::dataChanged, this, [this] { clipboardChanged(); });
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
    if (!isConnected() || transport_ == nullptr) {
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
    if (clipboard_ == nullptr) {
        return true;
    }
    if (const auto *text = std::get_if<wire::ClipboardTextUtf8>(&message)) {
        const QByteArray bytes(text->text.data(), static_cast<qsizetype>(text->text.size()));
        lastReceivedClipboardDigest_ = digestText(bytes);
        clipboard_->setText(QString::fromUtf8(bytes), QClipboard::Clipboard);
        return true;
    }

    if (const auto *image = std::get_if<wire::ClipboardImagePng>(&message)) {
        QByteArray png(reinterpret_cast<const char *>(image->png.data()),
                       static_cast<qsizetype>(image->png.size()));
        QBuffer buffer(&png);
        if (!buffer.open(QIODevice::ReadOnly)) {
            qWarning() << "Could not read the guest clipboard PNG";
            return false;
        }
        QImageReader reader(&buffer, "PNG");
        if (!imageWithinLimit(reader.size())) {
            qWarning() << "Guest clipboard image dimensions exceed the supported limit";
            return false;
        }
        const QImage decoded = reader.read();
        if (decoded.isNull()) {
            qWarning() << "Guest sent a PNG frame Qt could not decode";
            return false;
        }
        lastReceivedClipboardDigest_ = digestImage(decoded);
        clipboard_->setImage(decoded, QClipboard::Clipboard);
        return true;
    }

    return false;
}

void BridgeClient::clipboardChanged() {
    if (clipboard_ == nullptr) {
        return;
    }
    const QMimeData *mimeData = clipboard_->mimeData(QClipboard::Clipboard);
    if (mimeData == nullptr) {
        lastReceivedClipboardDigest_.clear();
        return;
    }

    if (mimeData->hasImage()) {
        const QImage image = qvariant_cast<QImage>(mimeData->imageData());
        if (image.isNull()) {
            qWarning() << "Could not read the image from the host clipboard";
            lastReceivedClipboardDigest_.clear();
            return;
        }
        if (!imageWithinLimit(image.size())) {
            qWarning() << "Host clipboard image dimensions exceed the supported limit";
            lastReceivedClipboardDigest_.clear();
            return;
        }
        const QByteArray digest = digestImage(image);
        if (digest == lastReceivedClipboardDigest_) {
            return;
        }

        QByteArray png;
        QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
            qWarning() << "Could not encode the host clipboard image as PNG";
            return;
        }
        lastReceivedClipboardDigest_.clear();
        const auto *data = reinterpret_cast<const std::uint8_t *>(png.constData());
        sendMessage(wire::ClipboardImagePng{
            wire::Bytes(data, data + static_cast<std::size_t>(png.size()))});
        return;
    }

    if (mimeData->hasText()) {
        const QByteArray text = mimeData->text().toUtf8();
        if (text.isEmpty()) {
            lastReceivedClipboardDigest_.clear();
            return;
        }
        if (digestText(text) == lastReceivedClipboardDigest_) {
            return;
        }
        lastReceivedClipboardDigest_.clear();
        sendMessage(wire::ClipboardTextUtf8{text.toStdString()});
        return;
    }

    lastReceivedClipboardDigest_.clear();
}

void BridgeClient::protocolError(wire::FrameError error) {
    qWarning() << "Invalid guest bridge frame; error" << static_cast<int>(error)
               << (tcpSocket_ ? "- reconnecting" : "- disconnecting");
    incoming_.clear();
    abortTransport();
}

QByteArray BridgeClient::digestText(const QByteArray &text) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("T", 1));
    hash.addData(text);
    return hash.result();
}

QByteArray BridgeClient::digestImage(const QImage &image) {
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("I", 1));
    addImageDimensions(hash, rgba.width(), rgba.height());
    const qsizetype rowSize = static_cast<qsizetype>(rgba.width()) * 4;
    for (int row = 0; row < rgba.height(); ++row) {
        hash.addData(
            QByteArrayView(reinterpret_cast<const char *>(rgba.constScanLine(row)), rowSize));
    }
    return hash.result();
}

} // namespace vqt
