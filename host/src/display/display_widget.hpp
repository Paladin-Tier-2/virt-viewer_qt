#pragma once

#include "display/dmabuf_snapshot.hpp"
#include "display/frame_fence.hpp"
#include "display/frame_presenter.hpp"
#include "input/keymap.hpp"
#include "input/pointer_resampler.hpp"
#include "input/resample_timer.hpp"
#include "unique_fd.hpp"
#include "vm/qemu_dbus.hpp"

#include <QCursor>
#include <QImage>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPointF>
#include <QTimer>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <array>
#include <chrono>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <variant>

class QFocusEvent;
class QLabel;
class QKeyEvent;
class QMouseEvent;
class QResizeEvent;
class QWheelEvent;
class QNativeGestureEvent;

namespace vqt {

class PtpInput;
class FullscreenTextureRenderer;

class DisplayWidget final : public QOpenGLWidget {
  public:
    explicit DisplayWidget(QWidget *parent = nullptr);
    ~DisplayWidget() override;

    QemuDisplayCallbacks listenerCallbacks();
    void setQemuClient(QemuDbusClient *client) noexcept;
    void setPtpInput(PtpInput *input);

    void setMouseScrollGain(double gain) noexcept { mouseScrollGain_ = gain; }

    void setFullscreenToggleHandler(std::function<void()> handler);
    void setPointerRefreshMilliHz(std::uint32_t refreshMilliHz);
    bool overlayVisible() const noexcept { return presenter_.overlayVisible(); }

  protected:
    void initializeGL() override;
    void paintGL() override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool event(QEvent *event) override;

  private:
    struct NoBacking {};

    struct SoftwareBacking {
        QImage image;
        bool dirty = true;
    };

    struct DmaBufBacking {
        UniqueFd fd;
        DmaBufLayout layout{};
        EGLImageKHR image = EGL_NO_IMAGE_KHR;
        bool firstUpdate  = true;
        GLuint texture    = 0;
    };

    struct DisplayMetrics {
        std::uint64_t paintedFrames         = 0;
        std::uint64_t paintedSoftwareFrames = 0;
        std::uint64_t paintedDmaBufFrames   = 0;
        std::uint64_t exportedFences        = 0;

        std::uint64_t importAttempts  = 0;
        std::uint64_t importSuccesses = 0;
        std::uint64_t importFailures  = 0;

        std::uint64_t updateCalls           = 0;
        std::uint64_t updatesRendered       = 0;
        std::uint64_t paintCpuTimeNs        = 0;
        std::uint64_t paintCpuSamples       = 0;
        std::uint64_t submissionTimeNs      = 0;
        std::uint64_t submissionSamples     = 0;
        std::uint64_t maxSubmissionWindowNs = 0;

        std::chrono::steady_clock::time_point windowStart{};
        std::uint64_t lastReportedUpdateCalls       = 0;
        std::uint64_t lastReportedUpdatesRendered   = 0;
        std::uint64_t lastReportedPaintCpuTimeNs    = 0;
        std::uint64_t lastReportedPaintCpuSamples   = 0;
        std::uint64_t lastReportedSubmissionTimeNs  = 0;
        std::uint64_t lastReportedSubmissionSamples = 0;

        std::array<std::uint64_t, 4> intervalBuckets{};
        std::optional<std::chrono::steady_clock::time_point> firstUpdate;
        std::optional<std::chrono::steady_clock::time_point> lastUpdate;
        bool firstDmaBufFrameLogged   = false;
        bool firstSoftwareFrameLogged = false;
    };

    using ScanoutBacking = std::variant<NoBacking, SoftwareBacking, DmaBufBacking>;

    void setDmaBuf(UniqueFd fd, const DmaBufLayout &layout);
    void setSoftwareScanout(std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                            std::uint32_t format, wire::Bytes data);
    void updateSoftware(int x, int y, int width, int height, std::uint32_t stride,
                        std::uint32_t format, wire::Bytes data);
    void defineCursor(int width, int height, int hotX, int hotY, wire::Bytes data);
    UniqueFd consumeDmaBufUpdate(const FrameDamage &damage);
    UniqueFd consumeDmaBufUpdateOnGuiThread(const FrameDamage &damage);
    bool drawTexture(GLuint texture, bool y0Top);
    void reportDmaBufPerformance();
    void showScanoutError(const QString &message);
    void clearScanoutError();
    void releaseSource();
    void destroyBacking();
    bool importDmaBuf(DmaBufBacking &buffer, QString *error);
    void releaseDmaBuf(DmaBufBacking &buffer);
    std::vector<DmaBufFormat> dmaBufFormats() const;
    bool registerDmaBuf(std::uint64_t id, UniqueFd fd, const DmaBufLayout &layout);
    void unregisterDmaBuf(std::uint64_t id);
    void releasePool();
    void scheduleResize();
    void submitUIInfo();
    void sendPointerPosition(const QPointF &position);
    void onPointerResampleTick();
    void resetPointerResampler();
    void sendWheelButton(std::uint32_t button);
    void updatePtpTarget();
    static std::optional<QImage::Format> softwareImageFormat(std::uint32_t pixmanFormat);

    QemuDbusClient *qemuClient_ = nullptr;
    PtpInput *ptpInput_         = nullptr;
    bool pointerInside_         = false;
    PressedKeySet pressedKeys_;
    std::uint32_t pressedMouseButtons_ = 0;
    QPoint touchpadWheelRemainder_;
    double mouseScrollGain_ = 1.0;
    PointerResampler pointerResampler_;
    ResampleTimer pointerResampleTimer_{this};
    bool pointerResampleDisabled_ = false;
    std::function<void()> fullscreenToggleHandler_;

    QOpenGLFunctions *gl_ = nullptr;
    bool glReady_         = false;
    std::unique_ptr<FullscreenTextureRenderer> renderer_;
    EGLDisplay eglDisplay_                  = EGL_NO_DISPLAY;
    PFNEGLCREATEIMAGEKHRPROC createImage_   = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC destroyImage_ = nullptr;
    using ImageTargetTexture                = void (*)(unsigned int, void *);
    ImageTargetTexture imageTargetTexture_  = nullptr;
    ScanoutBacking backing_                 = NoBacking{};
    GLuint softwareTexture_                 = 0;

    std::map<std::uint64_t, DmaBufBacking> buffers_;
    std::uint64_t activeBuffer_ = 0;
    DmaBufSnapshot dmaBufSnapshot_;
    QSize framebufferSize_;
    FrameFence frameFence_;
    FramePresenter presenter_;

    std::uint32_t guestWidth_         = 0;
    std::uint32_t guestHeight_        = 0;
    std::uint32_t lastUiWidth_        = 0;
    std::uint32_t lastUiHeight_       = 0;
    std::uint32_t lastRefreshMilliHz_ = 0;
    QMetaObject::Connection screenChanged_;
    QMetaObject::Connection refreshChanged_;
    QTimer resizeTimer_;

    QLabel *scanoutError_ = nullptr;
    QCursor guestCursor_;
    bool hasGuestCursor_     = false;
    bool guestCursorVisible_ = true;

    DisplayMetrics metrics_;
};

} // namespace vqt
