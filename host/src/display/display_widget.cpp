#include "display/display_widget.hpp"
#include "display/fullscreen_texture_renderer.hpp"
#include "display/refresh_rate.hpp"
#include "input/ptp_input.hpp"

#include <QDebug>
#include <QLabel>
#include <QOpenGLContext>
#include <QPixmap>
#include <QResizeEvent>
#include <QScreen>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

namespace vqt {

namespace {
constexpr int ResizeDebounceMs  = 300;
constexpr int MinGuestDimension = 64;
} // namespace

DisplayWidget::DisplayWidget(QWidget *parent)
    : QOpenGLWidget(parent), renderer_(std::make_unique<FullscreenTextureRenderer>()),
      presenter_(*this) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    if (qEnvironmentVariable("VQT_DIRECT_CAPTURE") != "0")
        setUpdateBehavior(QOpenGLWidget::PartialUpdate);
    connect(this, &QOpenGLWidget::resized, this,
            [this] { framebufferSize_ = size() * devicePixelRatioF(); });
    connect(this, &QOpenGLWidget::aboutToResize, this, [this] {
        framebufferSize_ = {};
        if (!dmaBufSnapshot_.inWidget()) return;
        makeCurrent();
        if (QOpenGLContext::currentContext() != context() ||
            !dmaBufSnapshot_.preserveWidget(*gl_)) {
            dmaBufSnapshot_.reset();
            qWarning() << "Could not preserve the display before resizing";
        }
        doneCurrent();
    });
    scanoutError_ = new QLabel(this);
    scanoutError_->setAlignment(Qt::AlignCenter);
    scanoutError_->setWordWrap(true);
    scanoutError_->setAttribute(Qt::WA_TransparentForMouseEvents);
    scanoutError_->setStyleSheet(
        QStringLiteral("QLabel { color: white; background: rgba(48, 0, 0, 230); "
                       "padding: 20px; }"));
    scanoutError_->setGeometry(rect());
    scanoutError_->hide();
    resizeTimer_.setSingleShot(true);
    resizeTimer_.setInterval(ResizeDebounceMs);
    connect(&resizeTimer_, &QTimer::timeout, this, &DisplayWidget::submitUIInfo);
    pointerResampleDisabled_ =
        QString::fromUtf8(qgetenv("VQT_POINTER_RESAMPLE")).trimmed() == QStringLiteral("0");
    if (!pointerResampleDisabled_) {
        pointerResampleTimer_.setCallback([this] { onPointerResampleTick(); });
    }
}

DisplayWidget::~DisplayWidget() {
    resizeTimer_.stop();
    qInfo() << "Display backing summary: software frames=" << metrics_.paintedSoftwareFrames
            << "DMA-BUF frames=" << metrics_.paintedDmaBufFrames
            << "DMA-BUF import attempts=" << metrics_.importAttempts
            << "successes=" << metrics_.importSuccesses << "failures=" << metrics_.importFailures;
    qInfo() << "DMA-BUF updates:" << metrics_.updateCalls << "captures:" << metrics_.updatesRendered
            << "native fences:" << metrics_.exportedFences
            << "interval buckets (<4.17, 4.17-8.33, 8.33-16.67, >=16.67 ms):"
            << metrics_.intervalBuckets[0] << metrics_.intervalBuckets[1]
            << metrics_.intervalBuckets[2] << metrics_.intervalBuckets[3];
    if (metrics_.firstUpdate && metrics_.lastUpdate &&
        *metrics_.lastUpdate > *metrics_.firstUpdate) {
        const double intervalSeconds =
            std::chrono::duration<double>(*metrics_.lastUpdate - *metrics_.firstUpdate).count();
        qInfo() << "DMA-BUF update rate:"
                << static_cast<double>(metrics_.updateCalls - 1) / intervalSeconds << "Hz over"
                << intervalSeconds << "seconds";
    }
    if (metrics_.paintCpuSamples != 0 && metrics_.submissionSamples != 0) {
        qInfo() << "DMA-BUF update mean snapshot process CPU time:"
                << static_cast<double>(metrics_.paintCpuTimeNs) /
                       static_cast<double>(metrics_.paintCpuSamples) / 1.0e6
                << "ms; mean GPU submission:"
                << static_cast<double>(metrics_.submissionTimeNs) /
                       static_cast<double>(metrics_.submissionSamples) / 1.0e6
                << "ms";
    }
    if (context() != nullptr && isValid()) {
        makeCurrent();
        presenter_.releaseGl(*gl_);
        destroyBacking();
        releasePool();
        renderer_->release();
        doneCurrent();
    } else {
        presenter_.discardGlHandle();
        destroyBacking();
        releasePool();
    }
}

QemuDisplayCallbacks DisplayWidget::listenerCallbacks() {
    return {
        [this](UniqueFd fd, const DmaBufLayout &layout) { setDmaBuf(std::move(fd), layout); },
        [this](const FrameDamage &damage) { return consumeDmaBufUpdate(damage); },
        [this](std::uint32_t width, std::uint32_t height, std::uint32_t stride,
               std::uint32_t format, wire::Bytes data) {
        setSoftwareScanout(width, height, stride, format, std::move(data));
    },
        [this](int x, int y, int width, int height, std::uint32_t stride, std::uint32_t format,
               wire::Bytes data) {
        updateSoftware(x, y, width, height, stride, format, std::move(data));
    },
        [this] {
        if (glReady_) {
            makeCurrent();
        }
        destroyBacking();
        if (glReady_) {
            doneCurrent();
        }
        clearScanoutError();
        update();
    },
        [this](int, int, int on) {
        guestCursorVisible_ = on != 0;
        if (!guestCursorVisible_) {
            setCursor(Qt::BlankCursor);
        } else if (hasGuestCursor_) {
            setCursor(guestCursor_);
        }
    },
        [this](int width, int height, int hotX, int hotY, wire::Bytes data) {
        defineCursor(width, height, hotX, hotY, std::move(data));
    },
        {[this] { return dmaBufFormats(); },
         [this](std::uint64_t id, UniqueFd fd, const DmaBufLayout &layout) {
        return registerDmaBuf(id, std::move(fd), layout);
    }, [this](std::uint64_t id) { unregisterDmaBuf(id); }},
    };
}

void DisplayWidget::setQemuClient(QemuDbusClient *client) noexcept {
    qemuClient_          = client;
    pressedMouseButtons_ = 0;
    lastUiWidth_ = lastUiHeight_ = lastRefreshMilliHz_ = 0;
    resetPointerResampler();
    scheduleResize();
}

void DisplayWidget::setFullscreenToggleHandler(std::function<void()> handler) {
    fullscreenToggleHandler_ = std::move(handler);
}

void DisplayWidget::showScanoutError(const QString &message) {
    qWarning().noquote() << message;
    scanoutError_->setText(message);
    scanoutError_->setGeometry(rect());
    scanoutError_->raise();
    scanoutError_->show();
}

void DisplayWidget::clearScanoutError() {
    scanoutError_->hide();
}

void DisplayWidget::showEvent(QShowEvent *event) {
    QOpenGLWidget::showEvent(event);
    auto trackScreen = [this](QScreen *screen) {
        QObject::disconnect(refreshChanged_);
        if (screen)
            refreshChanged_ = connect(screen, &QScreen::refreshRateChanged, this,
                                      &DisplayWidget::scheduleResize);
        scheduleResize();
    };
    QObject::disconnect(screenChanged_);
    if (auto *handle = window()->windowHandle()) {
        screenChanged_ = connect(handle, &QWindow::screenChanged, this, trackScreen);
        trackScreen(handle->screen());
    }
}

void DisplayWidget::resizeEvent(QResizeEvent *event) {
    QOpenGLWidget::resizeEvent(event);
    scanoutError_->setGeometry(rect());
    resetPointerResampler();
    scheduleResize();
}

void DisplayWidget::defineCursor(int width, int height, int hotX, int hotY, wire::Bytes data) {
    const std::uint64_t required =
        width > 0 && height > 0
            ? static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4U
            : 0;
    if (required == 0 || required > data.size() || required > 16ULL * 1024ULL * 1024ULL) {
        qWarning() << "Rejected invalid QEMU cursor image";
        return;
    }

    QImage image(reinterpret_cast<const uchar *>(data.data()), width, height, width * 4,
                 QImage::Format_ARGB32);
    QPixmap pixmap = QPixmap::fromImage(image.copy());
    if (pixmap.isNull()) {
        return;
    }
    const qreal ratio = devicePixelRatioF();
    pixmap.setDevicePixelRatio(ratio);
    const int logicalHotX =
        std::clamp(static_cast<int>(std::lround(static_cast<qreal>(hotX) / ratio)), 0,
                   std::max(0, static_cast<int>(std::ceil(width / ratio)) - 1));
    const int logicalHotY =
        std::clamp(static_cast<int>(std::lround(static_cast<qreal>(hotY) / ratio)), 0,
                   std::max(0, static_cast<int>(std::ceil(height / ratio)) - 1));
    guestCursor_    = QCursor(pixmap, logicalHotX, logicalHotY);
    hasGuestCursor_ = true;
    if (guestCursorVisible_) {
        setCursor(guestCursor_);
    }
}

void DisplayWidget::scheduleResize() {
    resizeTimer_.start();
}

void DisplayWidget::submitUIInfo() {
    if (!qemuClient_ || !isVisible())
        return;

    auto *handle = window()->windowHandle();
    auto *output = handle ? handle->screen() : nullptr;
    const double hz = output ? output->refreshRate() : 0;
    const auto rate = refreshMilliHz(qgetenv("VQT_REFRESH_HZ"), hz);
    if (!rate) {
        qCritical() << "Cannot negotiate display refresh. Waiting for a supported screen rate"
                    << hz << "Hz or set VQT_REFRESH_HZ (60-240).";
        return;
    }
    if (ptpInput_) {
        ptpInput_->setRefreshMilliHz(*rate);
    }
    setPointerRefreshMilliHz(*rate);

    const auto physicalWidth =
        static_cast<std::uint32_t>(std::lround(static_cast<double>(width()) * devicePixelRatioF()));
    const auto physicalHeight = static_cast<std::uint32_t>(
        std::lround(static_cast<double>(height()) * devicePixelRatioF()));
    if (physicalWidth < MinGuestDimension || physicalHeight < MinGuestDimension ||
        (physicalWidth == lastUiWidth_ && physicalHeight == lastUiHeight_ &&
         *rate == lastRefreshMilliHz_)) {
        return;
    }

    qemuClient_->setUIInfo(physicalWidth, physicalHeight, *rate);
    lastUiWidth_        = physicalWidth;
    lastUiHeight_       = physicalHeight;
    lastRefreshMilliHz_ = *rate;
}

} // namespace vqt
