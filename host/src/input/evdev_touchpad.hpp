#pragma once

#include "input/raw_ptp_model.hpp"
#include "unique_fd.hpp"

#include <QObject>
#include <QSocketNotifier>
#include <QString>

#include <functional>
#include <memory>

namespace vqt {

class EvdevTouchpad : public QObject {
  public:
    struct Info {
        QString devicePath;
        QString deviceName;
        ptp::RawPadGeometry geometry;
    };

    static std::unique_ptr<EvdevTouchpad> open(const ptp::RawPadGeometry &ptpTarget,
                                               const QString &explicitPath = {},
                                               QObject *parent             = nullptr);

    ~EvdevTouchpad() override;

    const Info &info() const noexcept { return info_; }

    void setSyncHandler(std::function<void(const ptp::RawSlotSnapshot &)> handler) {
        syncHandler_ = std::move(handler);
    }

    void setErrorHandler(std::function<void()> handler) { errorHandler_ = std::move(handler); }

  private:
    EvdevTouchpad(UniqueFd fd, Info info, int slotCount, QObject *parent);
    void readEvents();
    void resyncSlots();
    void handleFatalError();

    UniqueFd fd_;
    Info info_;
    int slotCount_   = 0;
    int currentSlot_ = 0;
    bool dropping_   = false;
    ptp::RawSlotSnapshot slots_{};
    QSocketNotifier *notifier_ = nullptr;
    std::function<void(const ptp::RawSlotSnapshot &)> syncHandler_;
    std::function<void()> errorHandler_;
};

} // namespace vqt
