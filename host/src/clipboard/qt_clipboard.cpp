#include "clipboard/host_clipboard.hpp"

#include <QBuffer>
#include <QByteArrayView>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDebug>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMimeData>
#include <QPromise>

#include <algorithm>
#include <cstring>
#include <utility>

namespace vqt {
namespace {

void addU32(QCryptographicHash &hash, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        const char byte = static_cast<char>(value >> shift);
        hash.addData(QByteArrayView(&byte, 1));
    }
}

QByteArray digestText(std::span<const std::uint8_t> text) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("T", 1));
    hash.addData(QByteArrayView(reinterpret_cast<const char *>(text.data()),
                                static_cast<qsizetype>(text.size())));
    return hash.result();
}

QByteArray digestImage(const QImage &image) {
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("I", 1));
    addU32(hash, static_cast<std::uint32_t>(rgba.width()));
    addU32(hash, static_cast<std::uint32_t>(rgba.height()));
    const qsizetype rowSize = static_cast<qsizetype>(rgba.width()) * 4;
    for (int row = 0; row < rgba.height(); ++row) {
        hash.addData(
            QByteArrayView(reinterpret_cast<const char *>(rgba.constScanLine(row)), rowSize));
    }
    return hash.result();
}

QByteArray digestRaw(std::span<const std::uint8_t> bytes) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("P", 1));
    hash.addData(QByteArrayView(reinterpret_cast<const char *>(bytes.data()),
                                static_cast<qsizetype>(bytes.size())));
    return hash.result();
}

std::optional<std::vector<std::uint8_t>> encodeQImageToPng(const QImage &image) {
    if (image.isNull() || !validImageDimensions(image.width(), image.height())) {
        return std::nullopt;
    }
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
        return std::nullopt;
    }
    const std::span<const std::uint8_t> view(
        reinterpret_cast<const std::uint8_t *>(png.constData()),
        static_cast<std::size_t>(png.size()));
    if (!validPngPayload(view)) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>(view.begin(), view.end());
}

class QtClipboard final : public HostClipboard {
  public:
    explicit QtClipboard(QObject *parent = nullptr)
        : HostClipboard(parent), clipboard_(QGuiApplication::clipboard()), encoder_(this) {}

    ~QtClipboard() override {
        encoder_.cancel(false);
        if (clipboard_ != nullptr) {
            clipboard_->disconnect(this);
        }
    }

    void start(Callbacks callbacks) override {
        callbacks_ = std::move(callbacks);
        if (clipboard_ != nullptr) {
            connect(clipboard_, &QClipboard::dataChanged, this, [this] { handleDataChanged(); });
        }
    }

    bool supportsLazyOffer() const noexcept override { return false; }

    void
    readSelection(std::uint8_t format,
                  std::function<void(std::optional<std::vector<std::uint8_t>>)> done) override {
        if (!done) {
            return;
        }
        encoder_.cancel(true);
        if (clipboard_ == nullptr) {
            done(std::nullopt);
            return;
        }
        const QMimeData *mimeData = clipboard_->mimeData(QClipboard::Clipboard);
        if (mimeData == nullptr) {
            done(std::nullopt);
            return;
        }

        if (format == wire::FormatText) {
            if (!mimeData->hasText()) {
                done(std::nullopt);
                return;
            }
            const QByteArray text = mimeData->text().toUtf8();
            if (text.isEmpty() || static_cast<std::size_t>(text.size()) > wire::MaxTextBytes) {
                done(std::nullopt);
                return;
            }
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(text.size()));
            std::memcpy(bytes.data(), text.constData(), bytes.size());
            if (!wire::isValidUtf8(bytes)) {
                done(std::nullopt);
                return;
            }
            done(std::move(bytes));
            return;
        }

        if (format == wire::FormatHtml) {
            const auto raw = mimeData->data(QStringLiteral("text/html"));
            if (static_cast<std::size_t>(raw.size()) > wire::MaxHtmlBytes + 1) {
                done(std::nullopt);
                return;
            }
            wire::Bytes bytes(raw.begin(), raw.end());
            if (!normalizeClipboardHtml(bytes)) {
                done(std::nullopt);
                return;
            }
            done(std::move(bytes));
            return;
        }

        if (format == wire::FormatImagePng) {
            if (mimeData->hasFormat(QStringLiteral("image/png"))) {
                const QByteArray raw = mimeData->data(QStringLiteral("image/png"));
                const std::span<const std::uint8_t> view(
                    reinterpret_cast<const std::uint8_t *>(raw.constData()),
                    static_cast<std::size_t>(raw.size()));
                if (validPngPayload(view)) {
                    done(std::vector<std::uint8_t>(view.begin(), view.end()));
                    return;
                }
            }
            if (!mimeData->hasImage()) {
                done(std::nullopt);
                return;
            }
            const QImage image = qvariant_cast<QImage>(mimeData->imageData());
            if (image.isNull()) {
                qWarning() << "Could not read the image from the host clipboard";
                done(std::nullopt);
                return;
            }
            if (!validImageDimensions(image.width(), image.height())) {
                qWarning() << "Host clipboard image dimensions exceed the supported limit";
                done(std::nullopt);
                return;
            }
            encoder_.encodeImage(image, std::move(done));
            return;
        }

        done(std::nullopt);
    }

    void setOffer(std::uint8_t) override {}

    void completeTransfer(std::uint64_t, std::vector<std::uint8_t>) override {}

    void cancelTransfer(std::uint64_t) override {}

    void setData(std::uint8_t format, std::span<const std::uint8_t> bytes) override {
        if (clipboard_ == nullptr) {
            return;
        }
        if (format == wire::FormatText) {
            lastAppliedFormat_ = wire::FormatText;
            lastAppliedDigest_ = digestText(bytes);
            lastAppliedPngHash_.clear();
            clipboard_->setText(QString::fromUtf8(reinterpret_cast<const char *>(bytes.data()),
                                                  static_cast<qsizetype>(bytes.size())),
                                QClipboard::Clipboard);
            return;
        }
        if (format == wire::FormatHtml) {
            auto *data = new QMimeData();
            data->setData(QStringLiteral("text/html"),
                          QByteArray(reinterpret_cast<const char *>(bytes.data()),
                                     static_cast<qsizetype>(bytes.size())));
            lastAppliedFormat_ = wire::FormatHtml;
            lastAppliedDigest_ = digestRaw(bytes);
            lastAppliedPngHash_.clear();
            clipboard_->setMimeData(data);
            return;
        }
        if (format == wire::FormatImagePng) {
            QByteArray png(reinterpret_cast<const char *>(bytes.data()),
                           static_cast<qsizetype>(bytes.size()));
            QBuffer buffer(&png);
            if (!buffer.open(QIODevice::ReadOnly)) {
                qWarning() << "Could not read the guest clipboard PNG";
                return;
            }
            QImageReader reader(&buffer, "PNG");
            const QSize size = reader.size();
            if (!validImageDimensions(size.width(), size.height())) {
                qWarning() << "Guest clipboard image dimensions exceed the supported limit";
                return;
            }
            const QImage decoded = reader.read();
            if (decoded.isNull()) {
                qWarning() << "Guest sent a PNG frame Qt could not decode";
                return;
            }
            lastAppliedFormat_  = wire::FormatImagePng;
            lastAppliedDigest_  = digestImage(decoded);
            lastAppliedPngHash_ = digestRaw(bytes);
            clipboard_->setImage(decoded, QClipboard::Clipboard);
        }
    }

  private:
    void handleDataChanged() {
        encoder_.cancel(true);
        if (clipboard_ == nullptr) {
            return;
        }
        const QMimeData *mimeData = clipboard_->mimeData(QClipboard::Clipboard);
        if (mimeData == nullptr) {
            clearEchoState();
            if (callbacks_.onSelectionChanged) {
                callbacks_.onSelectionChanged(0);
            }
            return;
        }

        const bool hasPng   = mimeData->hasFormat(QStringLiteral("image/png"));
        const bool hasImage = hasPng || mimeData->hasImage();
        const bool hasText  = mimeData->hasText();

        if (isEchoOfLastApplied(mimeData, hasPng, hasImage, hasText)) {
            return;
        }
        clearEchoState();

        std::uint8_t formats = 0;
        if (hasText) {
            formats |= wire::FormatText;
        }
        if (hasImage) {
            formats |= wire::FormatImagePng;
        }
        if (mimeData->hasHtml()) {
            formats |= wire::FormatHtml;
        }
        if (callbacks_.onSelectionChanged) {
            callbacks_.onSelectionChanged(formats);
        }
    }

    bool isEchoOfLastApplied(const QMimeData *mimeData, bool hasPng, bool hasImage,
                             bool hasText) const {
        if (lastAppliedDigest_.isEmpty()) {
            return false;
        }
        if (lastAppliedFormat_ == wire::FormatHtml && mimeData->hasHtml() && !hasText &&
            !hasImage) {
            const auto raw = mimeData->data(QStringLiteral("text/html"));
            return digestRaw({reinterpret_cast<const std::uint8_t *>(raw.constData()),
                              static_cast<std::size_t>(raw.size())}) == lastAppliedDigest_;
        }
        if (lastAppliedFormat_ == wire::FormatText && hasText && !hasImage &&
            !mimeData->hasHtml()) {
            const QByteArray text = mimeData->text().toUtf8();
            const std::span<const std::uint8_t> view(
                reinterpret_cast<const std::uint8_t *>(text.constData()),
                static_cast<std::size_t>(text.size()));
            return digestText(view) == lastAppliedDigest_;
        }
        if (lastAppliedFormat_ == wire::FormatImagePng && hasImage && !mimeData->hasHtml()) {
            if (hasPng && !lastAppliedPngHash_.isEmpty()) {
                const QByteArray raw = mimeData->data(QStringLiteral("image/png"));
                const std::span<const std::uint8_t> view(
                    reinterpret_cast<const std::uint8_t *>(raw.constData()),
                    static_cast<std::size_t>(raw.size()));
                if (digestRaw(view) == lastAppliedPngHash_) {
                    return true;
                }
            }
            const QImage image = qvariant_cast<QImage>(mimeData->imageData());
            return !image.isNull() && digestImage(image) == lastAppliedDigest_;
        }
        return false;
    }

    void clearEchoState() {
        lastAppliedFormat_ = 0;
        lastAppliedDigest_.clear();
        lastAppliedPngHash_.clear();
    }

    QClipboard *clipboard_ = nullptr;
    AsyncPngEncoder encoder_;
    Callbacks callbacks_;
    std::uint8_t lastAppliedFormat_ = 0;
    QByteArray lastAppliedDigest_;
    QByteArray lastAppliedPngHash_;
};

} // namespace

AsyncPngEncoder::AsyncPngEncoder(QObject *parent) : QObject(parent), watcher_(this) {
    pool_.setMaxThreadCount(1);
    connect(&watcher_, &QFutureWatcher<std::optional<std::vector<std::uint8_t>>>::finished, this,
            [this] {
        if (!watcher_.isFinished() || activeGen_ != generation_ || !pendingDone_) {
            return;
        }
        auto result = watcher_.future().takeResult();
        auto done   = std::move(pendingDone_);
        done(std::move(result));
    });
}

AsyncPngEncoder::~AsyncPngEncoder() {
    cancel(false);
    watcher_.disconnect(this);
    pool_.clear();
    pool_.waitForDone();
}

void AsyncPngEncoder::encodeImage(QImage image, Done done) {
    startTask([img = std::move(image)]() { return encodeQImageToPng(img); }, std::move(done));
}

void AsyncPngEncoder::encodeEncodedBytes(std::vector<std::uint8_t> raw, Done done) {
    startTask([bytes = std::move(raw)]() -> std::optional<std::vector<std::uint8_t>> {
        QByteArray input = QByteArray::fromRawData(reinterpret_cast<const char *>(bytes.data()),
                                                   static_cast<qsizetype>(bytes.size()));
        QBuffer inBuf(&input);
        if (!inBuf.open(QIODevice::ReadOnly)) {
            return std::nullopt;
        }
        QImageReader reader(&inBuf);
        const QSize size = reader.size();
        if (!validImageDimensions(size.width(), size.height())) {
            return std::nullopt;
        }
        return encodeQImageToPng(reader.read());
    }, std::move(done));
}

void AsyncPngEncoder::cancel(bool notify) {
    if (cancelFlag_) {
        cancelFlag_->store(true, std::memory_order_relaxed);
        cancelFlag_.reset();
    }
    ++generation_;
    auto done = std::move(pendingDone_);
    if (notify && done) {
        done(std::nullopt);
    }
}

void AsyncPngEncoder::startTask(std::function<std::optional<std::vector<std::uint8_t>>()> work,
                                Done done) {
    cancel(true);
    auto flag    = std::make_shared<std::atomic<bool>>(false);
    cancelFlag_  = flag;
    activeGen_   = generation_;
    pendingDone_ = std::move(done);

    auto promise = std::make_shared<QPromise<std::optional<std::vector<std::uint8_t>>>>();
    auto future  = promise->future();
    watcher_.setFuture(future);

    // Qt < 6.6 requires QThreadPool::start callables to be copy-constructible.
    pool_.start([promise, work = std::move(work), flag]() {
        promise->start();
        if (!flag->load(std::memory_order_relaxed)) {
            promise->addResult(work());
        } else {
            promise->addResult(std::nullopt);
        }
        promise->finish();
    });
}

bool validImageDimensions(int width, int height) noexcept {
    return width > 0 && height > 0 &&
           static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) <=
               wire::MaxImagePixels;
}

bool normalizeClipboardHtml(wire::Bytes &bytes) {
    // Some sources include a terminating NUL. The wire carries only the fragment.
    if (!bytes.empty() && bytes.back() == 0) {
        bytes.pop_back();
    }
    return !bytes.empty() && bytes.size() <= wire::MaxHtmlBytes &&
           std::find(bytes.begin(), bytes.end(), 0) == bytes.end() && wire::isValidUtf8(bytes);
}

bool validPngPayload(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > wire::MaxPngBytes || !wire::hasPngSignature(bytes)) {
        return false;
    }
    QByteArray view = QByteArray::fromRawData(reinterpret_cast<const char *>(bytes.data()),
                                              static_cast<qsizetype>(bytes.size()));
    QBuffer buffer(&view);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return false;
    }
    QImageReader reader(&buffer, "PNG");
    const QSize size = reader.size();
    return validImageDimensions(size.width(), size.height());
}

std::unique_ptr<HostClipboard> createQtClipboard(QObject *parent) {
    return std::make_unique<QtClipboard>(parent);
}

} // namespace vqt
