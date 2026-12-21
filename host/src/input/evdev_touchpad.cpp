#include "input/evdev_touchpad.hpp"

#include <QDir>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace vqt {
namespace {

bool testBit(const unsigned char *bits, int bit) noexcept {
    return (bits[bit / 8] & (1U << (bit % 8))) != 0U;
}

bool probeTouchpad(
    int fd,
    const ptp::RawPadGeometry &ptpTarget,
    ptp::RawPadGeometry &outGeom,
    QString &outName,
    int &outSlotCount) {
    unsigned char evBits[(EV_MAX + 7) / 8]{};
    unsigned char absBits[(ABS_MAX + 7) / 8]{};
    unsigned char propBits[(INPUT_PROP_MAX + 7) / 8]{};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0 ||
        !testBit(evBits, EV_ABS) ||
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) < 0 ||
        ioctl(fd, EVIOCGPROP(sizeof(propBits)), propBits) < 0) {
        return false;
    }
    if (!testBit(propBits, INPUT_PROP_POINTER) ||
        testBit(propBits, INPUT_PROP_DIRECT) ||
        !testBit(absBits, ABS_MT_SLOT) ||
        !testBit(absBits, ABS_MT_TRACKING_ID) ||
        !testBit(absBits, ABS_MT_POSITION_X) ||
        !testBit(absBits, ABS_MT_POSITION_Y)) {
        return false;
    }

    input_absinfo slotInfo{};
    input_absinfo xInfo{};
    input_absinfo yInfo{};
    if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slotInfo) < 0 ||
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &xInfo) < 0 ||
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &yInfo) < 0) {
        return false;
    }
    if (xInfo.maximum <= xInfo.minimum || yInfo.maximum <= yInfo.minimum ||
        slotInfo.minimum != 0 || slotInfo.maximum < 1) {
        return false;
    }

    char nameBuf[256]{};
    if (ioctl(fd, EVIOCGNAME(sizeof(nameBuf) - 1), nameBuf) >= 0) {
        outName = QString::fromUtf8(nameBuf);
    }
    outSlotCount = std::clamp(
        slotInfo.maximum + 1,
        2,
        static_cast<int>(ptp::MaxContacts));
    outGeom = ptpTarget;
    outGeom.minX = xInfo.minimum;
    outGeom.maxX = xInfo.maximum;
    outGeom.resX = xInfo.resolution;
    outGeom.minY = yInfo.minimum;
    outGeom.maxY = yInfo.maximum;
    outGeom.resY = yInfo.resolution;
    return true;
}

std::vector<int> readMtSlots(int fd, std::uint32_t code, int count) {
    struct MtReq {
        std::uint32_t code;
        std::int32_t values[ptp::MaxContacts];
    } req{};
    req.code = code;
    const int n = std::clamp(count, 0, static_cast<int>(ptp::MaxContacts));
    if (ioctl(fd, EVIOCGMTSLOTS(sizeof(std::uint32_t) + n * sizeof(std::int32_t)), &req) < 0) {
        return {};
    }
    return std::vector<int>(req.values, req.values + n);
}

} // namespace

std::unique_ptr<EvdevTouchpad> EvdevTouchpad::open(
    const ptp::RawPadGeometry &ptpTarget,
    const QString &explicitPath,
    QObject *parent) {
    QStringList candidates;
    if (!explicitPath.isEmpty()) {
        candidates.push_back(explicitPath);
    } else {
        QDir dir(QStringLiteral("/dev/input"));
        const auto entries = dir.entryList(
            {QStringLiteral("event*")},
            QDir::System | QDir::Readable,
            QDir::Name);
        for (const auto &entry : entries) {
            candidates.push_back(dir.filePath(entry));
        }
    }

    for (const auto &path : candidates) {
        const QByteArray native = path.toLocal8Bit();
        UniqueFd fd(::open(native.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (!fd) {
            continue;
        }
        ptp::RawPadGeometry geom{};
        QString name;
        int slotCount = 0;
        if (probeTouchpad(fd.get(), ptpTarget, geom, name, slotCount)) {
            Info info{path, name, geom};
            return std::unique_ptr<EvdevTouchpad>(
                new EvdevTouchpad(std::move(fd), std::move(info), slotCount, parent));
        }
    }
    return nullptr;
}

EvdevTouchpad::EvdevTouchpad(UniqueFd fd, Info info, int slotCount, QObject *parent)
    : QObject(parent), fd_(std::move(fd)), info_(std::move(info)), slotCount_(slotCount) {
    resyncSlots();
    notifier_ = new QSocketNotifier(fd_.get(), QSocketNotifier::Read, this);
    connect(notifier_, &QSocketNotifier::activated, this, [this] { readEvents(); });
}

EvdevTouchpad::~EvdevTouchpad() {
    if (notifier_) {
        notifier_->setEnabled(false);
    }
}

void EvdevTouchpad::resyncSlots() {
    slots_ = {};
    input_absinfo curSlot{};
    if (ioctl(fd_.get(), EVIOCGABS(ABS_MT_SLOT), &curSlot) >= 0) {
        currentSlot_ = curSlot.value;
    } else {
        currentSlot_ = 0;
    }
    const auto tids = readMtSlots(fd_.get(), ABS_MT_TRACKING_ID, slotCount_);
    const auto xs = readMtSlots(fd_.get(), ABS_MT_POSITION_X, slotCount_);
    const auto ys = readMtSlots(fd_.get(), ABS_MT_POSITION_Y, slotCount_);
    if (static_cast<int>(tids.size()) == slotCount_ &&
        static_cast<int>(xs.size()) == slotCount_ &&
        static_cast<int>(ys.size()) == slotCount_) {
        for (int i = 0; i < slotCount_; ++i) {
            const auto idx = static_cast<std::size_t>(i);
            slots_[idx] = ptp::RawSlot{
                .active = tids[idx] >= 0,
                .trackingId = tids[idx],
                .x = xs[idx],
                .y = ys[idx],
            };
        }
    }
}

void EvdevTouchpad::handleFatalError() {
    if (notifier_) {
        notifier_->setEnabled(false);
    }
    fd_.reset();
    if (errorHandler_) {
        errorHandler_();
    }
}

void EvdevTouchpad::readEvents() {
    std::array<input_event, 64> events{};
    for (;;) {
        const ssize_t bytes = ::read(fd_.get(), events.data(), sizeof(events));
        if (bytes < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            handleFatalError();
            return;
        }
        if (bytes == 0) {
            handleFatalError();
            return;
        }
        const std::size_t count = static_cast<std::size_t>(bytes) / sizeof(input_event);
        for (std::size_t i = 0; i < count; ++i) {
            const auto &ev = events[i];
            if (ev.type == EV_SYN) {
                if (ev.code == SYN_DROPPED) {
                    // Discard partial events until the next SYN_REPORT, then resync.
                    dropping_ = true;
                } else if (ev.code == SYN_REPORT) {
                    if (dropping_) {
                        dropping_ = false;
                        resyncSlots();
                    }
                    if (syncHandler_) {
                        syncHandler_(slots_);
                    }
                }
                continue;
            }
            if (dropping_ || ev.type != EV_ABS) {
                continue;
            }
            if (ev.code == ABS_MT_SLOT) {
                currentSlot_ = ev.value;
            } else if (currentSlot_ >= 0 && currentSlot_ < slotCount_) {
                auto &slot = slots_[static_cast<std::size_t>(currentSlot_)];
                if (ev.code == ABS_MT_TRACKING_ID) {
                    slot.trackingId = ev.value;
                    slot.active = ev.value >= 0;
                } else if (ev.code == ABS_MT_POSITION_X) {
                    slot.x = ev.value;
                } else if (ev.code == ABS_MT_POSITION_Y) {
                    slot.y = ev.value;
                }
            }
        }
    }
}

} // namespace vqt
