#include "bridge_client.hpp"

#include <QBuffer>
#include <QByteArrayView>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDebug>
#include <QGuiApplication>
#include <QHostAddress>
#include <QImage>
#include <QImageReader>
#include <QMimeData>
#include <QTcpSocket>

#include <algorithm>
#include <cstdint>
#include <span>
#include <variant>

namespace vqt {
namespace {

constexpr quint16 BridgePort = 47291;
constexpr qsizetype ReadChunkSize = 64 * 1024;
constexpr qsizetype MaximumFrameSize =
    static_cast<qsizetype>(wire::HeaderSize + wire::MaxPngBytes);
constexpr qint64 MaximumQueuedBytes = 32LL * 1024LL * 1024LL;

bool imageWithinLimit(const QSize &size) {
  return size.width() > 0 && size.height() > 0 &&
         static_cast<std::uint64_t>(size.width()) *
                 static_cast<std::uint64_t>(size.height()) <=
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
    : QObject(parent), socket_(new QTcpSocket(this)),
      clipboard_(QGuiApplication::clipboard()) {
  socket_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
  socket_->setReadBufferSize(MaximumFrameSize);
  reconnectTimer_.setSingleShot(true);
  reconnectTimer_.setInterval(1000);

  connect(&reconnectTimer_, &QTimer::timeout, this,
          [this] { connectToBridge(); });
  connect(socket_, &QTcpSocket::connected, this, [this] {
    incoming_.clear();
    connectionFailureLogged_ = false;
    qInfo() << "Connected to virtio-serial bridge on port" << BridgePort;
  });
  connect(socket_, &QTcpSocket::readyRead, this, [this] { readAvailable(); });
  connect(socket_, &QTcpSocket::disconnected, this, [this] {
    incoming_.clear();
    scheduleReconnect();
  });
  connect(socket_, &QTcpSocket::errorOccurred, this,
          [this](QAbstractSocket::SocketError error) {
            if (error != QAbstractSocket::RemoteHostClosedError &&
                !connectionFailureLogged_) {
              qWarning() << "Virtio-serial bridge connection failed:"
                         << socket_->errorString();
              connectionFailureLogged_ = true;
            }
            if (socket_->state() == QAbstractSocket::UnconnectedState) {
              scheduleReconnect();
            }
          });
  connect(clipboard_, &QClipboard::dataChanged, this,
          [this] { clipboardChanged(); });

  connectToBridge();
}

void BridgeClient::connectToBridge() {
  if (socket_->state() != QAbstractSocket::UnconnectedState) {
    return;
  }
  socket_->connectToHost(QHostAddress::LocalHost, BridgePort);
}

void BridgeClient::scheduleReconnect() {
  if (!reconnectTimer_.isActive()) {
    reconnectTimer_.start();
  }
}

bool BridgeClient::sendGesture(const wire::TouchGesture &gesture) {
  using Clock = std::chrono::steady_clock;
  const auto started = Clock::now();
  if (gestureMetricsStart_ == Clock::time_point{}) {
    gestureMetricsStart_ = started;
  }
  if (lastGestureSend_ != Clock::time_point{}) {
    maxGestureSendGapNanoseconds_ =
        std::max(maxGestureSendGapNanoseconds_,
                 static_cast<std::uint64_t>(
                     std::chrono::duration_cast<std::chrono::nanoseconds>(
                         started - lastGestureSend_)
                         .count()));
  }
  lastGestureSend_ = started;

  const qint64 queuedBefore = socket_->bytesToWrite();
  const bool sent = sendMessage(gesture);
  const auto completed = Clock::now();
  const auto sendTime = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(completed - started)
          .count());
  gestureSendTimeNanoseconds_ += sendTime;
  maxGestureSendTimeNanoseconds_ =
      std::max(maxGestureSendTimeNanoseconds_, sendTime);
  maxGestureQueueBytes_ =
      std::max({maxGestureQueueBytes_, queuedBefore, socket_->bytesToWrite()});
  ++gestureFrames_;
  if (!sent) {
    ++gestureSendFailures_;
  }

  const auto windowNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(completed -
                                                           gestureMetricsStart_)
          .count();
  if (windowNanoseconds >= 10'000'000'000LL ||
      gesture.phase == wire::GesturePhase::End ||
      gesture.phase == wire::GesturePhase::Cancel) {
    const double seconds = static_cast<double>(windowNanoseconds) / 1.0e9;
    if (seconds > 0.0) {
      qInfo() << "Gesture bridge window:" << gestureFrames_ << "frames at"
              << static_cast<double>(gestureFrames_) / seconds
              << "Hz; mean/max send"
              << static_cast<double>(gestureSendTimeNanoseconds_) /
                     static_cast<double>(gestureFrames_) / 1.0e6
              << "/"
              << static_cast<double>(maxGestureSendTimeNanoseconds_) / 1.0e6
              << "ms; max Qt queue" << maxGestureQueueBytes_
              << "bytes; max send gap"
              << static_cast<double>(maxGestureSendGapNanoseconds_) / 1.0e6
              << "ms; failures" << gestureSendFailures_;
    }
    gestureMetricsStart_ = completed;
    lastGestureSend_ = completed;
    gestureFrames_ = 0;
    gestureSendFailures_ = 0;
    gestureSendTimeNanoseconds_ = 0;
    maxGestureSendTimeNanoseconds_ = 0;
    maxGestureSendGapNanoseconds_ = 0;
    maxGestureQueueBytes_ = 0;
  }
  return sent;
}

bool BridgeClient::sendMessage(const wire::Message &message) {
  if (socket_->state() != QAbstractSocket::ConnectedState) {
    return false;
  }

  const auto encoded = wire::encodeFrame(message);
  if (const auto *error = std::get_if<wire::FrameError>(&encoded)) {
    qWarning() << "Could not encode bridge message; error"
               << static_cast<int>(*error);
    return false;
  }

  const auto &bytes = std::get<wire::Bytes>(encoded);
  if (socket_->bytesToWrite() + static_cast<qint64>(bytes.size()) >
      MaximumQueuedBytes) {
    qWarning() << "Bridge write queue exceeded its limit; reconnecting";
    socket_->abort();
    scheduleReconnect();
    return false;
  }

  const qint64 written =
      socket_->write(reinterpret_cast<const char *>(bytes.data()),
                     static_cast<qint64>(bytes.size()));
  if (written != static_cast<qint64>(bytes.size())) {
    qWarning() << "Could not queue a complete bridge frame:"
               << socket_->errorString();
    socket_->abort();
    scheduleReconnect();
    return false;
  }
  return true;
}

void BridgeClient::readAvailable() {
  while (socket_->bytesAvailable() > 0) {
    const QByteArray chunk = socket_->read(ReadChunkSize);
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
    const auto *data =
        reinterpret_cast<const std::uint8_t *>(incoming_.constData());
    const std::span<const std::uint8_t> bytes(
        data, static_cast<std::size_t>(incoming_.size()));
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
      socket_->abort();
      incoming_.clear();
      scheduleReconnect();
      return false;
    }
    incoming_.remove(0, static_cast<qsizetype>(frame.bytesConsumed));
  }
  return true;
}

bool BridgeClient::handleMessage(const wire::Message &message) {
  if (const auto *text = std::get_if<wire::ClipboardTextUtf8>(&message)) {
    const QByteArray bytes(text->text.data(),
                           static_cast<qsizetype>(text->text.size()));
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
      qWarning()
          << "Guest clipboard image dimensions exceed the supported limit";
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

  qWarning() << "Guest sent a host-only touch gesture frame";
  return false;
}

void BridgeClient::clipboardChanged() {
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
      qWarning()
          << "Host clipboard image dimensions exceed the supported limit";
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
             << "- reconnecting";
  incoming_.clear();
  socket_->abort();
  scheduleReconnect();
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
    hash.addData(QByteArrayView(
        reinterpret_cast<const char *>(rgba.constScanLine(row)), rowSize));
  }
  return hash.result();
}

} // namespace vqt
