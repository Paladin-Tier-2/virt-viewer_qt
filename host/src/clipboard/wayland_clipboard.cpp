#include "clipboard/host_clipboard.hpp"

#include <QGuiApplication>

#if defined(VQT_WAYLAND_DATA_CONTROL) && QT_FEATURE_wayland == 1
#include "ext-data-control-client.h"
#include "unique_fd.hpp"

#include <QDebug>
#include <QSocketNotifier>
#include <QTimer>
#include <fcntl.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vqt {
namespace {

constexpr const char *SourceMarkerMime    = "application/x-vqt-clipboard-source";
constexpr int ReadTimeoutMs               = 1500;
constexpr int PendingTransferTimeoutMs    = 3500;
constexpr int AsyncWriteTimeoutMs         = 5000;
constexpr std::size_t MaxPendingOffers    = 32;
constexpr std::size_t MaxMimesPerOffer    = 128;
constexpr std::size_t MaxPendingTransfers = 16;
constexpr std::size_t MaxAsyncWriters     = 16;
constexpr std::size_t MaxRawImageBytes    = 64U * 1024U * 1024U;
constexpr std::size_t PipeReadChunkBytes  = 64U * 1024U;

bool debugEnabled() {
    static const bool enabled = qEnvironmentVariableIsSet("VQT_CLIPBOARD_DEBUG");
    return enabled;
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string_view trimAsciiSpace(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

bool hasUtf8Charset(std::string_view mime, std::string_view type) noexcept {
    const std::size_t semi = mime.find(';');
    if (semi == std::string_view::npos) {
        return false;
    }
    if (!equalsIgnoreCase(trimAsciiSpace(mime.substr(0, semi)), type)) {
        return false;
    }
    std::string_view rest = mime.substr(semi + 1);
    while (!rest.empty()) {
        const std::size_t next = rest.find(';');
        const std::string_view param =
            trimAsciiSpace(next == std::string_view::npos ? rest : rest.substr(0, next));
        const std::size_t eq = param.find('=');
        if (eq != std::string_view::npos) {
            const std::string_view key = trimAsciiSpace(param.substr(0, eq));
            std::string_view val       = trimAsciiSpace(param.substr(eq + 1));
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                val = val.substr(1, val.size() - 2);
            }
            if (equalsIgnoreCase(key, "charset") && equalsIgnoreCase(val, "utf-8")) {
                return true;
            }
        }
        if (next == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(next + 1);
    }
    return false;
}

bool isUtf8TextMime(std::string_view mime) noexcept {
    return hasUtf8Charset(mime, "text/plain") || equalsIgnoreCase(mime, "UTF8_STRING") ||
           equalsIgnoreCase(trimAsciiSpace(mime), "text/plain");
}

bool isHtmlMime(std::string_view mime) noexcept {
    return equalsIgnoreCase(trimAsciiSpace(mime), "text/html") || hasUtf8Charset(mime, "text/html");
}

bool isSupportedImageMime(std::string_view mime) noexcept {
    return equalsIgnoreCase(mime, "image/png") || equalsIgnoreCase(mime, "image/bmp") ||
           equalsIgnoreCase(mime, "image/jpeg") || equalsIgnoreCase(mime, "image/webp") ||
           equalsIgnoreCase(mime, "image/tiff");
}

std::uint8_t classifyMimes(const std::vector<std::string> &mimes) {
    std::uint8_t formats = 0;
    for (const auto &mime : mimes) {
        if (isUtf8TextMime(mime)) {
            formats |= wire::FormatText;
        } else if (isHtmlMime(mime)) {
            formats |= wire::FormatHtml;
        } else if (isSupportedImageMime(mime)) {
            formats |= wire::FormatImagePng;
        }
    }
    return formats;
}

bool hasMarkerMime(const std::vector<std::string> &mimes) {
    return std::any_of(mimes.begin(), mimes.end(),
                       [](const std::string &mime) { return mime == SourceMarkerMime; });
}

std::optional<std::string> pickMimeForFormat(const std::vector<std::string> &mimes,
                                             std::uint8_t format) {
    if (format == wire::FormatText) {
        for (const auto &mime : mimes) {
            if (hasUtf8Charset(mime, "text/plain")) {
                return mime;
            }
        }
        for (const auto &mime : mimes) {
            if (equalsIgnoreCase(mime, "UTF8_STRING")) {
                return mime;
            }
        }
        for (const auto &mime : mimes) {
            if (equalsIgnoreCase(trimAsciiSpace(mime), "text/plain")) {
                return mime;
            }
        }
        return std::nullopt;
    }
    if (format == wire::FormatHtml) {
        for (const auto &mime : mimes) {
            if (isHtmlMime(mime)) {
                return mime;
            }
        }
    }
    if (format == wire::FormatImagePng) {
        static constexpr std::array<const char *, 5> ImagePreference{
            "image/png", "image/bmp", "image/jpeg", "image/webp", "image/tiff",
        };
        for (const char *preferred : ImagePreference) {
            for (const auto &mime : mimes) {
                if (equalsIgnoreCase(mime, preferred)) {
                    return mime;
                }
            }
        }
    }
    return std::nullopt;
}

std::uint8_t formatForRequestedMime(std::string_view mime) noexcept {
    if (equalsIgnoreCase(mime, "image/png")) {
        return wire::FormatImagePng;
    }
    if (isUtf8TextMime(mime)) {
        return wire::FormatText;
    }
    if (isHtmlMime(mime)) {
        return wire::FormatHtml;
    }
    return 0;
}

bool setNonBlocking(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

class WaylandClipboard final : public HostClipboard {
  public:
    explicit WaylandClipboard(QObject *parent = nullptr) : HostClipboard(parent), encoder_(this) {}

    ~WaylandClipboard() override { teardownWayland(false); }

    void start(Callbacks callbacks) override {
        callbacks_ = std::move(callbacks);
        if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
            activateFallback();
            return;
        }
        auto *wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
        display_      = wayland ? wayland->display() : nullptr;
        seat_         = wayland ? wayland->seat() : nullptr;
        if (!display_ || !seat_) {
            activateFallback();
            return;
        }

        static const wl_registry_listener registryListener{
            [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            if (self.manager_ ||
                std::strcmp(interface, ext_data_control_manager_v1_interface.name) != 0) {
                return;
            }
            self.managerGlobal_ = name;
            self.manager_       = static_cast<ext_data_control_manager_v1 *>(
                wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, 1));
            if (!self.manager_) {
                return;
            }
            self.bindDevice();
        }, [](void *data, wl_registry *, uint32_t name) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            if (self.manager_ && name == self.managerGlobal_) {
                self.teardownWayland(true);
                self.activateFallback();
            }
        }};

        static const wl_callback_listener syncListener{
            [](void *data, wl_callback *callback, uint32_t) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            wl_callback_destroy(callback);
            self.sync_ = nullptr;
            if (!self.device_) {
                self.teardownWayland(true);
                self.activateFallback();
            }
        }};

        registry_ = wl_display_get_registry(display_);
        if (!registry_) {
            activateFallback();
            return;
        }
        wl_registry_add_listener(registry_, &registryListener, this);
        sync_ = wl_display_sync(display_);
        if (!sync_) {
            teardownWayland(false);
            activateFallback();
            return;
        }
        wl_callback_add_listener(sync_, &syncListener, this);
        wl_display_flush(display_);
    }

    bool supportsLazyOffer() const noexcept override { return device_ != nullptr && !fallback_; }

    void
    readSelection(std::uint8_t format,
                  std::function<void(std::optional<std::vector<std::uint8_t>>)> done) override {
        if (!done) {
            return;
        }
        if (fallback_) {
            fallback_->readSelection(format, std::move(done));
            return;
        }
        cancelIncomingRead(true);
        if (!device_ || !currentOffer_) {
            done(std::nullopt);
            return;
        }
        startIncomingRead(format, std::move(done), false);
    }

    void setOffer(std::uint8_t formats) override {
        if (fallback_ || !device_) {
            return;
        }
        applySource(formats, true, nullptr);
    }

    void completeTransfer(std::uint64_t transferId, std::vector<std::uint8_t> bytes) override {
        if (fallback_) {
            fallback_->completeTransfer(transferId, std::move(bytes));
            return;
        }
        auto it = pendingTransfers_.find(transferId);
        if (it == pendingTransfers_.end()) {
            return;
        }
        UniqueFd fd = std::move(it->second.fd);
        pendingTransfers_.erase(it);
        startAsyncWrite(std::move(fd),
                        std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes)));
    }

    void cancelTransfer(std::uint64_t transferId) override {
        if (fallback_) {
            fallback_->cancelTransfer(transferId);
            return;
        }
        pendingTransfers_.erase(transferId);
    }

    void setData(std::uint8_t format, std::span<const std::uint8_t> bytes) override {
        if (fallback_) {
            fallback_->setData(format, bytes);
            return;
        }
        if (!device_) {
            pendingData_ =
                PendingData{format, std::vector<std::uint8_t>(bytes.begin(), bytes.end())};
            return;
        }
        auto shared = std::make_shared<const std::vector<std::uint8_t>>(bytes.begin(), bytes.end());
        applySource(format, false, std::move(shared));
    }

  private:
    struct IncomingRead {
        std::uint8_t format = 0;
        std::string mime;
        bool directPng       = false;
        bool retried         = false;
        std::size_t maxBytes = 0;
        UniqueFd fd;
        std::unique_ptr<QSocketNotifier> notifier;
        std::unique_ptr<QTimer> timeout;
        std::vector<std::uint8_t> buffer;
        std::function<void(std::optional<std::vector<std::uint8_t>>)> done;
    };

    struct PendingTransfer {
        UniqueFd fd;
        std::unique_ptr<QTimer> timeout;
    };

    struct AsyncWriter {
        UniqueFd fd;
        std::shared_ptr<const std::vector<std::uint8_t>> data;
        std::size_t offset = 0;
        std::unique_ptr<QSocketNotifier> notifier;
        std::unique_ptr<QTimer> timeout;
    };

    struct ActiveSource {
        ext_data_control_source_v1 *source = nullptr;
        std::uint8_t formats               = 0;
        bool lazy                          = false;
        std::shared_ptr<const std::vector<std::uint8_t>> eagerData;
    };

    struct PendingData {
        std::uint8_t format = 0;
        std::vector<std::uint8_t> bytes;
    };

    void bindDevice() {
        device_ = ext_data_control_manager_v1_get_data_device(manager_, seat_);
        if (!device_) {
            return;
        }

        static const ext_data_control_offer_v1_listener offerListener{
            [](void *data, ext_data_control_offer_v1 *offer, const char *mime) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            auto it    = self.pendingOffers_.find(offer);
            if (it == self.pendingOffers_.end() || !mime || it->second.size() >= MaxMimesPerOffer) {
                return;
            }
            it->second.emplace_back(mime);
        }};

        static const ext_data_control_device_v1_listener deviceListener{
            [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            if (!offer) {
                return;
            }
            if (self.pendingOffers_.size() >= MaxPendingOffers) {
                ext_data_control_offer_v1_destroy(offer);
                return;
            }
            self.pendingOffers_.emplace(offer, std::vector<std::string>{});
            ext_data_control_offer_v1_add_listener(offer, &offerListener, data);
        }, [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            static_cast<WaylandClipboard *>(data)->handleSelection(offer);
        }, [](void *data, ext_data_control_device_v1 *) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            self.teardownWayland(true);
            self.activateFallback();
        }, [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            auto &self = *static_cast<WaylandClipboard *>(data);
            if (offer) {
                self.pendingOffers_.erase(offer);
                ext_data_control_offer_v1_destroy(offer);
            }
        }};

        ext_data_control_device_v1_add_listener(device_, &deviceListener, this);
        wl_display_flush(display_);

        if (debugEnabled()) {
            qInfo() << "clipboard: bound Wayland ext_data_control_manager_v1";
        }

        if (pendingData_.has_value()) {
            auto data = std::move(*pendingData_);
            pendingData_.reset();
            auto shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(data.bytes));
            applySource(data.format, false, std::move(shared));
        }
    }

    void startIncomingRead(std::uint8_t format,
                           std::function<void(std::optional<std::vector<std::uint8_t>>)> done,
                           bool retried) {
        const auto mime = pickMimeForFormat(currentMimes_, format);
        if (!currentOffer_ || !mime) {
            done(std::nullopt);
            return;
        }

        int fds[2] = {-1, -1};
        if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) {
            done(std::nullopt);
            return;
        }
        UniqueFd readFd(fds[0]);
        UniqueFd writeFd(fds[1]);

        ext_data_control_offer_v1_receive(currentOffer_, mime->c_str(), writeFd.get());
        wl_display_flush(display_);
        // Close our copy of the write end so we observe EOF when the source closes its fd.
        writeFd.reset();

        const bool directPng       = equalsIgnoreCase(*mime, "image/png");
        const std::size_t maxBytes = format == wire::FormatText   ? wire::MaxTextBytes
                                     : format == wire::FormatHtml ? wire::MaxHtmlBytes + 1
                                     : directPng                  ? wire::MaxPngBytes
                                                                  : MaxRawImageBytes;

        auto read       = std::make_unique<IncomingRead>();
        read->format    = format;
        read->mime      = *mime;
        read->directPng = directPng;
        read->retried   = retried;
        read->maxBytes  = maxBytes;
        read->fd        = std::move(readFd);
        read->done      = std::move(done);
        read->notifier  = std::make_unique<QSocketNotifier>(read->fd.get(), QSocketNotifier::Read);
        read->timeout   = std::make_unique<QTimer>();
        read->timeout->setSingleShot(true);
        read->timeout->setInterval(ReadTimeoutMs);

        connect(read->notifier.get(), &QSocketNotifier::activated, this,
                [this] { handleReadReady(); });
        connect(read->timeout.get(), &QTimer::timeout, this, [this] {
            if (!incomingRead_) {
                return;
            }
            qWarning() << "Timed out reading host clipboard"
                       << QString::fromStdString(incomingRead_->mime);
            finishIncomingRead(std::nullopt);
        });
        read->timeout->start();
        incomingRead_ = std::move(read);

        if (debugEnabled()) {
            qInfo() << "clipboard: reading" << QString::fromStdString(incomingRead_->mime);
        }
    }

    void handleSelection(ext_data_control_offer_v1 *offer) {
        if (currentOffer_) {
            ext_data_control_offer_v1_destroy(currentOffer_);
            currentOffer_ = nullptr;
        }
        currentMimes_.clear();

        if (offer) {
            if (auto it = pendingOffers_.find(offer); it != pendingOffers_.end()) {
                currentMimes_ = std::move(it->second);
                pendingOffers_.erase(it);
            }
            currentOffer_ = offer;
        }

        if (!offer && clearedSelf_) {
            clearedSelf_          = false;
            initialSelectionSeen_ = true;
            cancelIncomingRead(true);
            return;
        }
        clearedSelf_ = false;

        if (hasMarkerMime(currentMimes_)) {
            // Never retain an offer pointing at our own active source.
            ext_data_control_offer_v1_destroy(currentOffer_);
            currentOffer_ = nullptr;
            currentMimes_.clear();
            cancelIncomingRead(true);
            initialSelectionSeen_ = true;
            return;
        }

        const std::uint8_t formats = classifyMimes(currentMimes_);

        // Clipboard managers like wl-clip-persist replace the selection within
        // milliseconds of a copy. Retry an in-flight read once without churning
        // BridgeClient's generation while the offered format stays available.
        if (incomingRead_) {
            // A second rich offer can have exactly the same MIME types but a
            // different fragment and fallback. Keep those generations separate.
            const bool rich = ((lastNotifiedFormats_ | formats) & wire::FormatHtml) != 0;
            if (!rich && currentOffer_ && !incomingRead_->retried &&
                pickMimeForFormat(currentMimes_, incomingRead_->format).has_value()) {
                auto old = std::move(incomingRead_);
                old->notifier.reset();
                old->timeout.reset();
                old->fd.reset();
                startIncomingRead(old->format, std::move(old->done), true);
                if (initialSelectionSeen_ && formats == lastNotifiedFormats_) {
                    return;
                }
            } else {
                cancelIncomingRead(true);
            }
        }

        if (!initialSelectionSeen_) {
            initialSelectionSeen_ = true;
            lastNotifiedFormats_  = formats;
            return;
        }

        lastNotifiedFormats_ = formats;
        if (debugEnabled()) {
            qInfo() << "clipboard: host selection changed formats=" << formats;
        }
        if (callbacks_.onSelectionChanged) {
            callbacks_.onSelectionChanged(formats);
        }
    }

    void applySource(std::uint8_t formats, bool lazy,
                     std::shared_ptr<const std::vector<std::uint8_t>> eagerData) {
        if (formats == 0) {
            if (activeSource_) {
                clearedSelf_ = true;
                destroyActiveSource();
                ext_data_control_device_v1_set_selection(device_, nullptr);
                wl_display_flush(display_);
            }
            return;
        }

        ext_data_control_source_v1 *source =
            ext_data_control_manager_v1_create_data_source(manager_);
        if (!source) {
            return;
        }

        static const ext_data_control_source_v1_listener sourceListener{
            [](void *data, ext_data_control_source_v1 *src, const char *mime, int32_t fd) {
            static_cast<WaylandClipboard *>(data)->handleSourceSend(src, mime, fd);
        }, [](void *data, ext_data_control_source_v1 *src) {
            static_cast<WaylandClipboard *>(data)->handleSourceCancelled(src);
        }};

        ext_data_control_source_v1_add_listener(source, &sourceListener, this);
        ext_data_control_source_v1_offer(source, SourceMarkerMime);
        if ((formats & wire::FormatHtml) != 0) {
            ext_data_control_source_v1_offer(source, "text/html");
        }
        if ((formats & wire::FormatText) != 0) {
            ext_data_control_source_v1_offer(source, "text/plain;charset=utf-8");
            ext_data_control_source_v1_offer(source, "UTF8_STRING");
            ext_data_control_source_v1_offer(source, "text/plain");
        }
        if ((formats & wire::FormatImagePng) != 0) {
            ext_data_control_source_v1_offer(source, "image/png");
        }

        // Replace selection atomically before destroying the old source so KWin
        // never emits a transient NULL selection that triggers clipboard managers.
        ext_data_control_source_v1 *oldSource = activeSource_ ? activeSource_->source : nullptr;
        pendingTransfers_.clear();
        clearedSelf_ = false;
        ext_data_control_device_v1_set_selection(device_, source);
        if (oldSource) {
            ext_data_control_source_v1_destroy(oldSource);
        }
        wl_display_flush(display_);

        activeSource_ = ActiveSource{source, formats, lazy, std::move(eagerData)};
    }

    void handleSourceSend(ext_data_control_source_v1 *src, const char *mime, int32_t rawFd) {
        UniqueFd fd(rawFd);
        if (!activeSource_ || activeSource_->source != src || !mime) {
            return;
        }
        if (std::strcmp(mime, SourceMarkerMime) == 0) {
            setNonBlocking(fd.get());
            const char marker = '1';
            (void)::write(fd.get(), &marker, 1);
            return;
        }
        const std::uint8_t format = formatForRequestedMime(mime);
        if (format == 0 || (activeSource_->formats & format) == 0) {
            return;
        }

        if (!activeSource_->lazy) {
            if (activeSource_->eagerData) {
                startAsyncWrite(std::move(fd), activeSource_->eagerData);
            }
            return;
        }

        if (pendingTransfers_.size() >= MaxPendingTransfers || !callbacks_.onTransferRequest) {
            return;
        }
        const std::uint64_t transferId = ++nextTransferId_;
        PendingTransfer transfer;
        transfer.fd      = std::move(fd);
        transfer.timeout = std::make_unique<QTimer>();
        transfer.timeout->setSingleShot(true);
        transfer.timeout->setInterval(PendingTransferTimeoutMs);
        connect(transfer.timeout.get(), &QTimer::timeout, this,
                [this, transferId] { pendingTransfers_.erase(transferId); });
        transfer.timeout->start();
        pendingTransfers_.emplace(transferId, std::move(transfer));

        if (debugEnabled()) {
            qInfo() << "clipboard: host requested transfer" << transferId << "format=" << format;
        }
        callbacks_.onTransferRequest(transferId, format);
    }

    void handleSourceCancelled(ext_data_control_source_v1 *src) {
        if (!activeSource_ || activeSource_->source != src) {
            ext_data_control_source_v1_destroy(src);
            return;
        }
        const bool wasLazy = activeSource_->lazy;
        destroyActiveSource();
        if (wasLazy && callbacks_.onOfferCancelled) {
            callbacks_.onOfferCancelled();
        }
    }

    void destroyActiveSource() {
        pendingTransfers_.clear();
        if (activeSource_) {
            if (activeSource_->source) {
                ext_data_control_source_v1_destroy(activeSource_->source);
            }
            activeSource_.reset();
        }
    }

    void startAsyncWrite(UniqueFd fd, std::shared_ptr<const std::vector<std::uint8_t>> data) {
        if (!fd || !data || data->empty() || writers_.size() >= MaxAsyncWriters) {
            return;
        }
        if (!setNonBlocking(fd.get())) {
            return;
        }

        std::size_t offset = 0;
        while (offset < data->size()) {
            const ssize_t n = ::write(fd.get(), data->data() + offset, data->size() - offset);
            if (n > 0) {
                offset += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            }
            return;
        }
        if (offset == data->size()) {
            return;
        }

        const std::uint64_t id = ++nextWriterId_;
        auto writer            = std::make_unique<AsyncWriter>();
        writer->fd             = std::move(fd);
        writer->data           = std::move(data);
        writer->offset         = offset;
        writer->notifier =
            std::make_unique<QSocketNotifier>(writer->fd.get(), QSocketNotifier::Write);
        writer->timeout = std::make_unique<QTimer>();
        writer->timeout->setSingleShot(true);
        writer->timeout->setInterval(AsyncWriteTimeoutMs);

        connect(writer->notifier.get(), &QSocketNotifier::activated, this,
                [this, id] { pumpAsyncWrite(id); });
        connect(writer->timeout.get(), &QTimer::timeout, this, [this, id] { writers_.erase(id); });
        writer->timeout->start();
        writers_.emplace(id, std::move(writer));
    }

    void pumpAsyncWrite(std::uint64_t id) {
        auto it = writers_.find(id);
        if (it == writers_.end()) {
            return;
        }
        auto &writer = *it->second;
        while (writer.offset < writer.data->size()) {
            const ssize_t n = ::write(writer.fd.get(), writer.data->data() + writer.offset,
                                      writer.data->size() - writer.offset);
            if (n > 0) {
                writer.offset += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return;
            }
            writers_.erase(it);
            return;
        }
        writers_.erase(it);
    }

    void handleReadReady() {
        if (!incomingRead_) {
            return;
        }
        std::array<std::uint8_t, PipeReadChunkBytes> chunk;
        for (;;) {
            const ssize_t n = ::read(incomingRead_->fd.get(), chunk.data(), chunk.size());
            if (n > 0) {
                const auto count = static_cast<std::size_t>(n);
                if (incomingRead_->buffer.size() + count > incomingRead_->maxBytes) {
                    qWarning() << "Host clipboard payload exceeded the size limit";
                    finishIncomingRead(std::nullopt);
                    return;
                }
                incomingRead_->buffer.insert(incomingRead_->buffer.end(), chunk.begin(),
                                             chunk.begin() + n);
                continue;
            }
            if (n == 0) {
                completeIncomingRead();
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            finishIncomingRead(std::nullopt);
            return;
        }
    }

    void completeIncomingRead() {
        auto read = std::move(incomingRead_);
        if (!read) {
            return;
        }
        read->notifier.reset();
        read->timeout.reset();
        read->fd.reset();

        if (read->buffer.empty()) {
            read->done(std::nullopt);
            return;
        }
        if (read->format == wire::FormatText || read->format == wire::FormatHtml) {
            const bool valid = read->format == wire::FormatHtml
                                   ? normalizeClipboardHtml(read->buffer)
                                   : wire::isValidUtf8(read->buffer);
            if (!valid) {
                read->done(std::nullopt);
                return;
            }
            read->done(std::move(read->buffer));
            return;
        }
        if (read->directPng) {
            if (!validPngPayload(read->buffer)) {
                qWarning() << "Host clipboard PNG failed header or dimension validation";
                read->done(std::nullopt);
                return;
            }
            read->done(std::move(read->buffer));
            return;
        }

        encoder_.encodeEncodedBytes(std::move(read->buffer), std::move(read->done));
    }

    void finishIncomingRead(std::optional<std::vector<std::uint8_t>> result) {
        auto read = std::move(incomingRead_);
        if (!read) {
            return;
        }
        read->notifier.reset();
        read->timeout.reset();
        read->fd.reset();
        if (read->done) {
            read->done(std::move(result));
        }
    }

    void cancelIncomingRead(bool notify) {
        encoder_.cancel(notify);
        if (incomingRead_) {
            if (notify) {
                finishIncomingRead(std::nullopt);
            } else {
                incomingRead_.reset();
            }
        }
    }

    void activateFallback() {
        if (fallback_) {
            return;
        }
        if (debugEnabled()) {
            qInfo() << "clipboard: falling back to QClipboard";
        }
        fallback_ = createQtClipboard(this);
        fallback_->start(callbacks_);
        if (pendingData_.has_value()) {
            auto data = std::move(*pendingData_);
            pendingData_.reset();
            fallback_->setData(data.format, data.bytes);
        }
    }

    void teardownWayland(bool notify) {
        const bool hadLazySource = activeSource_.has_value() && activeSource_->lazy;
        cancelIncomingRead(notify);
        writers_.clear();
        destroyActiveSource();
        if (currentOffer_) {
            ext_data_control_offer_v1_destroy(currentOffer_);
            currentOffer_ = nullptr;
        }
        currentMimes_.clear();
        for (auto &[offer, mimes] : pendingOffers_) {
            ext_data_control_offer_v1_destroy(offer);
        }
        pendingOffers_.clear();
        if (device_) {
            ext_data_control_device_v1_destroy(device_);
            device_ = nullptr;
        }
        if (manager_) {
            ext_data_control_manager_v1_destroy(manager_);
            manager_ = nullptr;
        }
        if (sync_) {
            wl_callback_destroy(sync_);
            sync_ = nullptr;
        }
        if (registry_) {
            wl_registry_destroy(registry_);
            registry_ = nullptr;
        }
        display_ = nullptr;
        seat_    = nullptr;
        if (notify && hadLazySource && callbacks_.onOfferCancelled) {
            callbacks_.onOfferCancelled();
        }
    }

    AsyncPngEncoder encoder_;
    Callbacks callbacks_;
    wl_display *display_                  = nullptr;
    wl_seat *seat_                        = nullptr;
    wl_registry *registry_                = nullptr;
    wl_callback *sync_                    = nullptr;
    ext_data_control_manager_v1 *manager_ = nullptr;
    ext_data_control_device_v1 *device_   = nullptr;
    uint32_t managerGlobal_               = 0;
    bool initialSelectionSeen_            = false;
    bool clearedSelf_                     = false;
    std::uint8_t lastNotifiedFormats_     = 0;

    ext_data_control_offer_v1 *currentOffer_ = nullptr;
    std::vector<std::string> currentMimes_;
    std::unordered_map<ext_data_control_offer_v1 *, std::vector<std::string>> pendingOffers_;

    std::optional<ActiveSource> activeSource_;
    std::uint64_t nextTransferId_ = 0;
    std::unordered_map<std::uint64_t, PendingTransfer> pendingTransfers_;
    std::uint64_t nextWriterId_ = 0;
    std::unordered_map<std::uint64_t, std::unique_ptr<AsyncWriter>> writers_;

    std::unique_ptr<IncomingRead> incomingRead_;
    std::optional<PendingData> pendingData_;
    std::unique_ptr<HostClipboard> fallback_;
};

} // namespace

std::unique_ptr<HostClipboard> createHostClipboard(QObject *parent) {
    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
        return std::make_unique<WaylandClipboard>(parent);
    }
    return createQtClipboard(parent);
}

} // namespace vqt

#else
namespace vqt {

std::unique_ptr<HostClipboard> createHostClipboard(QObject *parent) {
    return createQtClipboard(parent);
}

} // namespace vqt
#endif
