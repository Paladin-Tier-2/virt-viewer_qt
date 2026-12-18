#pragma once

#include "dmabuf_snapshot.hpp"
#include "frame_fence.hpp"
#include "gesture.hpp"
#include "keymap.hpp"
#include "qemu_dbus.hpp"
#include "unique_fd.hpp"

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

class BridgeClient;
class PtpRelay;
class FullscreenTextureRenderer;

class DisplayWidget final : public QOpenGLWidget {
public:
  explicit DisplayWidget(QWidget *parent = nullptr);
  ~DisplayWidget() override;

  QemuDisplayCallbacks listenerCallbacks();
  void setQemuClient(QemuDbusClient *client) noexcept;
  void setBridgeClient(BridgeClient *client) noexcept;
  void setPtpRelay(PtpRelay *relay) noexcept { ptpRelay_ = relay; }
  void setSyntheticTouchEnabled(bool enabled) noexcept;
  void setFullscreenToggleHandler(std::function<void()> handler);

protected:
  void initializeGL() override;
  void paintGL() override;
  void resizeEvent(QResizeEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;
  void keyReleaseEvent(QKeyEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void mouseReleaseEvent(QMouseEvent *event) override;
  void wheelEvent(QWheelEvent *event) override;
  void focusOutEvent(QFocusEvent *event) override;
  void leaveEvent(QEvent *event) override;
  bool event(QEvent *event) override;

private:
  struct NoBacking {};
  struct SoftwareBacking {
    QImage image;
    bool dirty = true;
  };
  struct DmaBufBacking {
    UniqueFd fd;
    EGLImageKHR image = EGL_NO_IMAGE_KHR;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint32_t fourcc = 0;
    std::uint64_t modifier = 0;
    bool y0Top = true;
  };
  using ScanoutBacking =
      std::variant<NoBacking, SoftwareBacking, DmaBufBacking>;

  void setDmaBuf(UniqueFd fd, std::uint32_t width, std::uint32_t height,
                 std::uint32_t stride, std::uint32_t fourcc,
                 std::uint64_t modifier, bool y0Top);
  void setSoftwareScanout(std::uint32_t width, std::uint32_t height,
                          std::uint32_t stride, std::uint32_t format,
                          wire::Bytes data);
  void updateSoftware(int x, int y, int width, int height, std::uint32_t stride,
                      std::uint32_t format, wire::Bytes data);
  void defineCursor(int width, int height, int hotX, int hotY,
                    wire::Bytes data);
  UniqueFd consumeDmaBufUpdate();
  bool drawTexture(GLuint texture, bool y0Top);
  void recordNativeGestureEvent(std::chrono::steady_clock::time_point started,
                                bool zoomUpdate);
  void reportDmaBufPerformance();
  void showScanoutError(const QString &message);
  void clearScanoutError();
  void destroyBacking();
  bool importPendingDmaBuf(QString *error);
  void scheduleResize();
  void submitUIInfo();
  void sendPointerPosition(const QPointF &position);
  void sendWheelButton(std::uint32_t button);
  void sendGestures(const std::vector<wire::TouchGesture> &gestures);
  QPointF normalizedGesturePosition(const QPointF &position) const;
  static std::optional<QImage::Format>
  softwareImageFormat(std::uint32_t pixmanFormat);

  QemuDbusClient *qemuClient_ = nullptr;
  BridgeClient *bridgeClient_ = nullptr;
  PtpRelay *ptpRelay_ = nullptr;
  QOpenGLFunctions *gl_ = nullptr;
  std::unique_ptr<FullscreenTextureRenderer> renderer_;
  EGLDisplay eglDisplay_ = EGL_NO_DISPLAY;
  PFNEGLCREATEIMAGEKHRPROC createImage_ = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroyImage_ = nullptr;
  using ImageTargetTexture = void (*)(unsigned int, void *);
  ImageTargetTexture imageTargetTexture_ = nullptr;
  ScanoutBacking backing_ = NoBacking{};
  GLuint texture_ = 0;
  DmaBufSnapshot dmaBufSnapshot_;
  FrameFence frameFence_;
  std::uint64_t exportedFences_ = 0;
  std::uint32_t guestWidth_ = 0;
  std::uint32_t guestHeight_ = 0;
  std::uint32_t lastUiWidth_ = 0;
  std::uint32_t lastUiHeight_ = 0;
  PressedKeySet pressedKeys_;
  GestureMachine gestures_;
  float pinchScale_ = 1.0F;
  bool pinchActive_ = false;
  bool syntheticTouchEnabled_ = false;
  QPoint touchpadWheelRemainder_;
  QTimer resizeTimer_;
  QTimer gestureHeartbeatTimer_;
  std::function<void()> fullscreenToggleHandler_;
  QLabel *scanoutError_ = nullptr;
  QCursor guestCursor_;
  std::uint64_t paintedFrames_ = 0;
  std::uint64_t paintedSoftwareFrames_ = 0;
  std::uint64_t paintedDmaBufFrames_ = 0;
  std::uint64_t dmaBufImportAttempts_ = 0;
  std::uint64_t dmaBufImportSuccesses_ = 0;
  std::uint64_t dmaBufImportFailures_ = 0;
  std::uint64_t dmaBufUpdateCalls_ = 0;
  std::uint64_t dmaBufUpdatesRendered_ = 0;
  std::uint64_t paintCpuTimeNanoseconds_ = 0;
  std::uint64_t paintCpuSamples_ = 0;
  std::uint64_t submissionTimeNanoseconds_ = 0;
  std::uint64_t submissionSamples_ = 0;
  std::uint64_t maxSubmissionWindowNanoseconds_ = 0;
  std::chrono::steady_clock::time_point nativeGestureWindowStart_;
  std::chrono::steady_clock::time_point lastNativeGestureEvent_;
  std::uint64_t nativeGestureEvents_ = 0;
  std::uint64_t nativeZoomUpdates_ = 0;
  std::uint64_t nativeGestureHandlerNanoseconds_ = 0;
  std::uint64_t maxNativeGestureHandlerNanoseconds_ = 0;
  std::uint64_t maxNativeGestureGapNanoseconds_ = 0;
  std::chrono::steady_clock::time_point dmaBufMetricsWindowStart_;
  std::uint64_t lastReportedDmaBufUpdateCalls_ = 0;
  std::uint64_t lastReportedDmaBufUpdatesRendered_ = 0;
  std::uint64_t lastReportedPaintCpuTimeNanoseconds_ = 0;
  std::uint64_t lastReportedPaintCpuSamples_ = 0;
  std::uint64_t lastReportedSubmissionTimeNanoseconds_ = 0;
  std::uint64_t lastReportedSubmissionSamples_ = 0;
  std::array<std::uint64_t, 4> dmaBufIntervalBuckets_{};
  std::optional<std::chrono::steady_clock::time_point> firstDmaBufUpdate_;
  std::optional<std::chrono::steady_clock::time_point> lastDmaBufUpdate_;
  bool firstDmaBufFrameLogged_ = false;
  bool firstSoftwareFrameLogged_ = false;
  bool hasGuestCursor_ = false;
  bool guestCursorVisible_ = true;
  bool glReady_ = false;
};

} // namespace vqt
