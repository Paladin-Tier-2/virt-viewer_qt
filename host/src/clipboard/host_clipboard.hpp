#pragma once

#include "clipboard/wire.hpp"

#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QThreadPool>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace vqt {

class HostClipboard : public QObject {
  public:
    struct Callbacks {
        std::function<void(std::uint8_t formats)> onSelectionChanged;
        std::function<void(std::uint64_t transferId, std::uint8_t format)> onTransferRequest;
        std::function<void()> onOfferCancelled;
    };

    explicit HostClipboard(QObject *parent = nullptr) : QObject(parent) {}

    ~HostClipboard() override = default;

    virtual void start(Callbacks callbacks)         = 0;
    virtual bool supportsLazyOffer() const noexcept = 0;

    virtual void
    readSelection(std::uint8_t format,
                  std::function<void(std::optional<std::vector<std::uint8_t>>)> done) = 0;

    virtual void setOffer(std::uint8_t formats)                                              = 0;
    virtual void completeTransfer(std::uint64_t transferId, std::vector<std::uint8_t> bytes) = 0;
    virtual void cancelTransfer(std::uint64_t transferId)                                    = 0;
    virtual void setData(std::uint8_t format, std::span<const std::uint8_t> bytes)           = 0;
};

// Encodes images to PNG on a private single-thread pool and delivers results on
// the owner's Qt thread through QFutureWatcher, draining on destruction.
class AsyncPngEncoder final : public QObject {
  public:
    using Done = std::function<void(std::optional<std::vector<std::uint8_t>>)>;

    explicit AsyncPngEncoder(QObject *parent = nullptr);
    ~AsyncPngEncoder() override;

    void encodeImage(QImage image, Done done);
    void encodeEncodedBytes(std::vector<std::uint8_t> raw, Done done);
    void cancel(bool notify);

  private:
    void startTask(std::function<std::optional<std::vector<std::uint8_t>>()> work, Done done);

    QThreadPool pool_;
    QFutureWatcher<std::optional<std::vector<std::uint8_t>>> watcher_;
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    Done pendingDone_;
    std::uint64_t generation_ = 0;
    std::uint64_t activeGen_  = 0;
};

bool validImageDimensions(int width, int height) noexcept;
bool validPngPayload(std::span<const std::uint8_t> bytes);
bool normalizeClipboardHtml(wire::Bytes &bytes);

std::unique_ptr<HostClipboard> createHostClipboard(QObject *parent = nullptr);
std::unique_ptr<HostClipboard> createQtClipboard(QObject *parent = nullptr);

} // namespace vqt
