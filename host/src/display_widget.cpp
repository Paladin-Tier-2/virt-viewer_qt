#include "display_widget.hpp"
#include "bridge_client.hpp"
#include "scanout.hpp"

#include <QDebug>
#include <QEvent>
#include <QFocusEvent>
#include <QInputDevice>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QOpenGLContext>
#include <QOpenGLShader>
#include <QPixmap>
#include <QRect>
#include <QResizeEvent>
#include <QThread>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <libdrm/drm_fourcc.h>
#include <pixman.h>
#include <stdexcept>
#include <utility>

namespace vqt {
namespace {

std::uint32_t clampCoordinate(double coordinate, int widgetExtent,
                              std::uint32_t guestExtent) {
  if (widgetExtent <= 0 || guestExtent == 0) {
    return 0;
  }
  const long rounded =
      std::lround(coordinate * static_cast<double>(guestExtent) /
                  static_cast<double>(widgetExtent));
  return static_cast<std::uint32_t>(
      std::clamp(rounded, 0L, static_cast<long>(guestExtent - 1)));
}

} // namespace

DisplayWidget::DisplayWidget(QWidget *parent) : QOpenGLWidget(parent) {
  setFocusPolicy(Qt::StrongFocus);
  setMouseTracking(true);
  setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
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
  resizeTimer_.setInterval(120);
  connect(&resizeTimer_, &QTimer::timeout, this, &DisplayWidget::submitUIInfo);
  gestureHeartbeatTimer_.setInterval(100);
  gestureHeartbeatTimer_.setTimerType(Qt::PreciseTimer);
  connect(&gestureHeartbeatTimer_, &QTimer::timeout, this, [this] {
    const auto heartbeat = gestures_.heartbeat();
    if (!heartbeat) {
      gestureHeartbeatTimer_.stop();
      return;
    }
    if (bridgeClient_ == nullptr || !bridgeClient_->sendGesture(*heartbeat)) {
      gestureHeartbeatTimer_.stop();
      gestures_.onFocusLost();
      pinchScale_ = 1.0F;
      pinchActive_ = false;
    }
  });
}

DisplayWidget::~DisplayWidget() {
  resizeTimer_.stop();
  gestureHeartbeatTimer_.stop();
  qInfo() << "Display backing summary: software frames="
          << paintedSoftwareFrames_ << "DMA-BUF frames=" << paintedDmaBufFrames_
          << "DMA-BUF import attempts=" << dmaBufImportAttempts_
          << "successes=" << dmaBufImportSuccesses_
          << "failures=" << dmaBufImportFailures_;
  qInfo() << "DMA-BUF updates:" << dmaBufUpdateCalls_
          << "rendered synchronously:" << dmaBufUpdatesRendered_
          << "interval buckets (<4.17, 4.17-8.33, 8.33-16.67, >=16.67 ms):"
          << dmaBufIntervalBuckets_;
  if (firstDmaBufUpdate_ && lastDmaBufUpdate_ &&
      *lastDmaBufUpdate_ > *firstDmaBufUpdate_) {
    const double intervalSeconds =
        std::chrono::duration<double>(*lastDmaBufUpdate_ - *firstDmaBufUpdate_)
            .count();
    qInfo() << "DMA-BUF update rate:"
            << static_cast<double>(dmaBufUpdateCalls_ - 1) / intervalSeconds
            << "Hz over" << intervalSeconds << "seconds";
  }
  if (paintCpuSamples_ != 0 && glFinishSamples_ != 0) {
    qInfo() << "DMA-BUF update mean snapshot process CPU time:"
            << static_cast<double>(paintCpuTimeNanoseconds_) /
                   static_cast<double>(paintCpuSamples_) / 1.0e6
            << "ms; mean glFinish wait:"
            << static_cast<double>(glFinishTimeNanoseconds_) /
                   static_cast<double>(glFinishSamples_) / 1.0e6
            << "ms";
  }
  if (context() != nullptr && isValid()) {
    makeCurrent();
    destroyBacking();
    vertexArrayObject_.destroy();
    vertexBuffer_.destroy();
    program_.reset();
    doneCurrent();
  } else {
    destroyBacking();
  }
}

QPointF
DisplayWidget::normalizedGesturePosition(const QPointF &position) const {
  const qreal normalizedX =
      width() > 0 ? position.x() / static_cast<qreal>(width()) : 0.5;
  const qreal normalizedY =
      height() > 0 ? position.y() / static_cast<qreal>(height()) : 0.5;
  return QPointF(std::clamp(normalizedX, 0.0, 1.0),
                 std::clamp(normalizedY, 0.0, 1.0));
}

QemuDisplayCallbacks DisplayWidget::listenerCallbacks() {
  return {
      [this](UniqueFd fd, std::uint32_t width, std::uint32_t height,
             std::uint32_t stride, std::uint32_t fourcc, std::uint64_t modifier,
             bool y0Top) {
        setDmaBuf(std::move(fd), width, height, stride, fourcc, modifier,
                  y0Top);
      },
      [this] { consumeDmaBufUpdate(); },
      [this](std::uint32_t width, std::uint32_t height, std::uint32_t stride,
             std::uint32_t format, wire::Bytes data) {
        setSoftwareScanout(width, height, stride, format, std::move(data));
      },
      [this](int x, int y, int width, int height, std::uint32_t stride,
             std::uint32_t format, wire::Bytes data) {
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
  };
}

void DisplayWidget::setQemuClient(QemuDbusClient *client) noexcept {
  qemuClient_ = client;
  scheduleResize();
}

void DisplayWidget::setBridgeClient(BridgeClient *client) noexcept {
  bridgeClient_ = client;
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

void DisplayWidget::clearScanoutError() { scanoutError_->hide(); }

void DisplayWidget::initializeGL() {
  gl_ = context()->functions();
  gl_->initializeOpenGLFunctions();
  dmaBufSnapshot_.reset();

  program_ = std::make_unique<QOpenGLShaderProgram>();
  constexpr char VertexShader[] = R"glsl(#version 330 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texturePosition;
out vec2 textureCoordinate;
void main()
{
    gl_Position = vec4(position, 0.0, 1.0);
    textureCoordinate = texturePosition;
}
)glsl";
  constexpr char FragmentShader[] = R"glsl(#version 330 core
in vec2 textureCoordinate;
uniform sampler2D sourceTexture;
out vec4 fragmentColor;
void main()
{
    vec4 color = texture(sourceTexture, textureCoordinate);
    fragmentColor = vec4(color.rgb, 1.0);
}
)glsl";

  if (!program_->addShaderFromSourceCode(QOpenGLShader::Vertex, VertexShader) ||
      !program_->addShaderFromSourceCode(QOpenGLShader::Fragment,
                                         FragmentShader) ||
      !program_->link()) {
    qWarning() << "Could not initialize display shader:" << program_->log();
    program_.reset();
    return;
  }

  if (!vertexArrayObject_.create()) {
    qWarning() << "Could not create display vertex array object";
    program_.reset();
    return;
  }
  vertexArrayObject_.bind();
  if (!vertexBuffer_.create() || !vertexBuffer_.bind()) {
    qWarning() << "Could not create display vertex buffer";
    vertexBuffer_.destroy();
    vertexArrayObject_.release();
    vertexArrayObject_.destroy();
    program_.reset();
    return;
  }
  vertexBuffer_.allocate(static_cast<int>(sizeof(Vertex) * 4));
  vertexBuffer_.release();
  vertexArrayObject_.release();

  eglDisplay_ = eglGetCurrentDisplay();
  createImage_ = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(
      eglGetProcAddress("eglCreateImageKHR"));
  destroyImage_ = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
      eglGetProcAddress("eglDestroyImageKHR"));
  imageTargetTexture_ = reinterpret_cast<ImageTargetTexture>(
      context()->getProcAddress("glEGLImageTargetTexture2DOES"));
  glReady_ = true;
  if (std::holds_alternative<DmaBufBacking>(backing_)) {
    QString error;
    if (!importPendingDmaBuf(&error)) {
      showScanoutError(error);
    }
  }
}

void DisplayWidget::paintGL() {
  if (!glReady_ || gl_ == nullptr || program_ == nullptr) {
    return;
  }

  gl_->glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
  gl_->glClear(GL_COLOR_BUFFER_BIT);

  if (auto *software = std::get_if<SoftwareBacking>(&backing_)) {
    if (software->dirty) {
      if (texture_ == 0) {
        gl_->glGenTextures(1, &texture_);
      }
      gl_->glBindTexture(GL_TEXTURE_2D, texture_);
      gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      gl_->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      gl_->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, software->image.width(),
                        software->image.height(), 0, GL_BGRA, GL_UNSIGNED_BYTE,
                        software->image.constBits());
      software->dirty = false;
    }
  }

  const bool isSoftware = std::holds_alternative<SoftwareBacking>(backing_);
  const auto *dma = std::get_if<DmaBufBacking>(&backing_);
  const GLuint presentTexture =
      isSoftware ? texture_ : (dma != nullptr ? dmaBufSnapshot_.texture() : 0);

  // The Qt repaint path must never sample QEMU's shared DMA-BUF.
  if (!drawTexture(presentTexture, true)) {
    return;
  }
  ++paintedFrames_;
  if (isSoftware) {
    ++paintedSoftwareFrames_;
    if (!firstSoftwareFrameLogged_) {
      firstSoftwareFrameLogged_ = true;
      qInfo() << "Rendered first QEMU software frame" << guestWidth_ << "x"
              << guestHeight_;
    }
  } else if (dma != nullptr) {
    ++paintedDmaBufFrames_;
    if (!firstDmaBufFrameLogged_) {
      firstDmaBufFrameLogged_ = true;
      qInfo() << "Rendered first QEMU DMA-BUF snapshot" << dma->width << "x"
              << dma->height;
    }
  }
}

bool DisplayWidget::drawTexture(GLuint texture, bool y0Top) {
  if (texture == 0 || program_ == nullptr || !program_->bind()) {
    return false;
  }
  const float topV = y0Top ? 1.0F : 0.0F;
  const float bottomV = y0Top ? 0.0F : 1.0F;
  const std::array<Vertex, 4> vertices{{
      {-1.0F, -1.0F, 0.0F, bottomV},
      {1.0F, -1.0F, 1.0F, bottomV},
      {-1.0F, 1.0F, 0.0F, topV},
      {1.0F, 1.0F, 1.0F, topV},
  }};

  vertexArrayObject_.bind();
  if (!vertexBuffer_.bind()) {
    vertexArrayObject_.release();
    program_->release();
    return false;
  }
  vertexBuffer_.write(0, vertices.data(), static_cast<int>(sizeof(vertices)));
  program_->enableAttributeArray(0);
  program_->setAttributeBuffer(0, GL_FLOAT, offsetof(Vertex, x), 2,
                               sizeof(Vertex));
  program_->enableAttributeArray(1);
  program_->setAttributeBuffer(1, GL_FLOAT, offsetof(Vertex, u), 2,
                               sizeof(Vertex));
  program_->setUniformValue("sourceTexture", 0);

  gl_->glActiveTexture(GL_TEXTURE0);
  gl_->glBindTexture(GL_TEXTURE_2D, texture);
  gl_->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  gl_->glBindTexture(GL_TEXTURE_2D, 0);

  vertexBuffer_.release();
  vertexArrayObject_.release();
  program_->release();
  return true;
}

void DisplayWidget::resizeEvent(QResizeEvent *event) {
  QOpenGLWidget::resizeEvent(event);
  scanoutError_->setGeometry(rect());
  scheduleResize();
}

void DisplayWidget::keyPressEvent(QKeyEvent *event) {
  const bool fullscreenShortcut =
      event->key() == Qt::Key_F11 ||
      (event->key() == Qt::Key_F &&
       event->modifiers().testFlag(Qt::ControlModifier) &&
       event->modifiers().testFlag(Qt::AltModifier));
  if (fullscreenShortcut && !event->isAutoRepeat()) {
    if (fullscreenToggleHandler_) {
      fullscreenToggleHandler_();
    }
    event->accept();
    return;
  }
  if (event->nativeScanCode() >= 8) {
    const auto qnumber = pressedKeys_.press(event->nativeScanCode() - 8);
    if (qnumber && qemuClient_ != nullptr) {
      qemuClient_->sendKey(*qnumber, true);
    }
  }
  event->accept();
}

void DisplayWidget::keyReleaseEvent(QKeyEvent *event) {
  if (!event->isAutoRepeat() && event->nativeScanCode() >= 8) {
    const auto qnumber = pressedKeys_.release(event->nativeScanCode() - 8);
    if (qnumber && qemuClient_ != nullptr) {
      qemuClient_->sendKey(*qnumber, false);
    }
  }
  event->accept();
}

void DisplayWidget::mouseMoveEvent(QMouseEvent *event) {
  sendPointerPosition(event->position());
  event->accept();
}

void DisplayWidget::mousePressEvent(QMouseEvent *event) {
  setFocus(Qt::MouseFocusReason);
  sendPointerPosition(event->position());
  std::uint32_t button = 0;
  switch (event->button()) {
  case Qt::LeftButton:
    button = 0;
    break;
  case Qt::MiddleButton:
    button = 1;
    break;
  case Qt::RightButton:
    button = 2;
    break;
  case Qt::BackButton:
    button = 5;
    break;
  case Qt::ForwardButton:
    button = 6;
    break;
  default:
    event->ignore();
    return;
  }
  if (qemuClient_ != nullptr) {
    qemuClient_->sendMouseButton(button, true);
  }
  event->accept();
}

void DisplayWidget::mouseReleaseEvent(QMouseEvent *event) {
  std::uint32_t button = 0;
  switch (event->button()) {
  case Qt::LeftButton:
    button = 0;
    break;
  case Qt::MiddleButton:
    button = 1;
    break;
  case Qt::RightButton:
    button = 2;
    break;
  case Qt::BackButton:
    button = 5;
    break;
  case Qt::ForwardButton:
    button = 6;
    break;
  default:
    event->ignore();
    return;
  }
  if (qemuClient_ != nullptr) {
    qemuClient_->sendMouseButton(button, false);
  }
  event->accept();
}

void DisplayWidget::wheelEvent(QWheelEvent *event) {
  const QInputDevice *device = event->device();
  if (device != nullptr &&
      device->type() == QInputDevice::DeviceType::TouchPad) {
    const QPoint delta = event->pixelDelta();
    const QPointF anchor = normalizedGesturePosition(event->position());
    sendGestures(gestures_.onTouchpadScroll(
        static_cast<float>(delta.x()), static_cast<float>(delta.y()),
        event->phase() == Qt::ScrollEnd, static_cast<float>(anchor.x()),
        static_cast<float>(anchor.y())));
    event->accept();
    return;
  }

  const QPoint delta = event->angleDelta();
  if (delta.y() > 0) {
    sendWheelButton(3);
  } else if (delta.y() < 0) {
    sendWheelButton(4);
  }
  if (delta.x() < 0) {
    sendWheelButton(7);
  } else if (delta.x() > 0) {
    sendWheelButton(8);
  }
  event->accept();
}

void DisplayWidget::focusOutEvent(QFocusEvent *event) {
  if (qemuClient_ != nullptr) {
    for (const QNumber qnumber : pressedKeys_.releaseAll()) {
      qemuClient_->sendKey(qnumber, false);
    }
  } else {
    pressedKeys_.releaseAll();
  }
  sendGestures(gestures_.onFocusLost());
  pinchScale_ = 1.0F;
  pinchActive_ = false;
  QOpenGLWidget::focusOutEvent(event);
}

void DisplayWidget::leaveEvent(QEvent *event) {
  sendGestures(gestures_.onFocusLost());
  pinchScale_ = 1.0F;
  pinchActive_ = false;
  QOpenGLWidget::leaveEvent(event);
}

bool DisplayWidget::event(QEvent *event) {
  if (event->type() == QEvent::NativeGesture) {
    const auto handlerStarted = std::chrono::steady_clock::now();
    auto *gesture = static_cast<QNativeGestureEvent *>(event);
    const bool zoomUpdate = gesture->gestureType() == Qt::ZoomNativeGesture;
    const QPointF delta = gesture->delta();
    const QPointF anchor = normalizedGesturePosition(gesture->position());
    switch (gesture->gestureType()) {
    case Qt::ZoomNativeGesture: {
      if (!pinchActive_) {
        pinchScale_ = 1.0F;
      }
      const qreal factor = 1.0 + gesture->value();
      if (std::isfinite(factor) && factor > 0.0) {
        pinchScale_ =
            std::clamp(pinchScale_ * static_cast<float>(factor), 0.01F, 100.0F);
        pinchActive_ = true;
        sendGestures(gestures_.onPinch(
            wire::GesturePhase::Update, static_cast<float>(delta.x()),
            static_cast<float>(delta.y()), pinchScale_,
            static_cast<float>(anchor.x()), static_cast<float>(anchor.y())));
      }
      event->accept();
      recordNativeGestureEvent(handlerStarted, zoomUpdate);
      return true;
    }
    case Qt::EndNativeGesture:
      if (!pinchActive_) {
        recordNativeGestureEvent(handlerStarted, zoomUpdate);
        return QOpenGLWidget::event(event);
      }
      sendGestures(
          gestures_.onPinch(wire::GesturePhase::End, 0.0F, 0.0F, pinchScale_));
      pinchScale_ = 1.0F;
      pinchActive_ = false;
      event->accept();
      recordNativeGestureEvent(handlerStarted, zoomUpdate);
      return true;
    default:
      recordNativeGestureEvent(handlerStarted, zoomUpdate);
      return QOpenGLWidget::event(event);
    }
  }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  if (event->type() == QEvent::DevicePixelRatioChange) {
    scheduleResize();
  }
#endif
  return QOpenGLWidget::event(event);
}

void DisplayWidget::recordNativeGestureEvent(
    std::chrono::steady_clock::time_point started, bool zoomUpdate) {
  using Clock = std::chrono::steady_clock;
  const auto completed = Clock::now();
  const auto handlerNanoseconds = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(completed - started)
          .count());
  if (nativeGestureEvents_ == 0) {
    nativeGestureWindowStart_ = started;
    lastNativeGestureEvent_ = Clock::time_point{};
  }
  if (lastNativeGestureEvent_ != Clock::time_point{}) {
    const auto gapNanoseconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            completed - lastNativeGestureEvent_)
            .count());
    maxNativeGestureGapNanoseconds_ =
        std::max(maxNativeGestureGapNanoseconds_, gapNanoseconds);
  }
  lastNativeGestureEvent_ = completed;
  ++nativeGestureEvents_;
  if (zoomUpdate) {
    ++nativeZoomUpdates_;
  }
  nativeGestureHandlerNanoseconds_ += handlerNanoseconds;
  maxNativeGestureHandlerNanoseconds_ =
      std::max(maxNativeGestureHandlerNanoseconds_, handlerNanoseconds);

  const auto windowNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          completed - nativeGestureWindowStart_)
          .count();
  if (windowNanoseconds < 10'000'000'000LL) {
    return;
  }

  const double seconds = static_cast<double>(windowNanoseconds) / 1.0e9;
  qInfo() << "Qt native gesture window:" << nativeGestureEvents_ << "events at"
          << static_cast<double>(nativeGestureEvents_) / seconds
          << "Hz; zoom updates"
          << static_cast<double>(nativeZoomUpdates_) / seconds
          << "Hz; mean/max handler"
          << static_cast<double>(nativeGestureHandlerNanoseconds_) /
                 static_cast<double>(nativeGestureEvents_) / 1.0e6
          << "/"
          << static_cast<double>(maxNativeGestureHandlerNanoseconds_) / 1.0e6
          << "ms; max event gap"
          << static_cast<double>(maxNativeGestureGapNanoseconds_) / 1.0e6
          << "ms";
  nativeGestureWindowStart_ = completed;
  lastNativeGestureEvent_ = completed;
  nativeGestureEvents_ = 0;
  nativeZoomUpdates_ = 0;
  nativeGestureHandlerNanoseconds_ = 0;
  maxNativeGestureHandlerNanoseconds_ = 0;
  maxNativeGestureGapNanoseconds_ = 0;
}

void DisplayWidget::reportDmaBufPerformance() {
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::now();
  const auto windowNanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          now - dmaBufMetricsWindowStart_)
          .count();
  if (windowNanoseconds < 10'000'000'000LL) {
    return;
  }

  const double seconds = static_cast<double>(windowNanoseconds) / 1.0e9;
  const auto updateCalls = dmaBufUpdateCalls_ - lastReportedDmaBufUpdateCalls_;
  const auto renderedUpdates =
      dmaBufUpdatesRendered_ - lastReportedDmaBufUpdatesRendered_;
  const auto paintCpuTime =
      paintCpuTimeNanoseconds_ - lastReportedPaintCpuTimeNanoseconds_;
  const auto paintCpuSamples = paintCpuSamples_ - lastReportedPaintCpuSamples_;
  const auto glFinishTime =
      glFinishTimeNanoseconds_ - lastReportedGlFinishTimeNanoseconds_;
  const auto glFinishSamples = glFinishSamples_ - lastReportedGlFinishSamples_;
  qInfo() << "DMA-BUF window:" << updateCalls << "updates at"
          << static_cast<double>(updateCalls) / seconds << "Hz;"
          << renderedUpdates << "synchronous captures; mean snapshot CPU"
          << (paintCpuSamples == 0
                  ? 0.0
                  : static_cast<double>(paintCpuTime) /
                        static_cast<double>(paintCpuSamples) / 1.0e6)
          << "ms; mean/max glFinish"
          << (glFinishSamples == 0
                  ? 0.0
                  : static_cast<double>(glFinishTime) /
                        static_cast<double>(glFinishSamples) / 1.0e6)
          << "/" << static_cast<double>(maxGlFinishWindowNanoseconds_) / 1.0e6
          << "ms";

  dmaBufMetricsWindowStart_ = now;
  lastReportedDmaBufUpdateCalls_ = dmaBufUpdateCalls_;
  lastReportedDmaBufUpdatesRendered_ = dmaBufUpdatesRendered_;
  lastReportedPaintCpuTimeNanoseconds_ = paintCpuTimeNanoseconds_;
  lastReportedPaintCpuSamples_ = paintCpuSamples_;
  lastReportedGlFinishTimeNanoseconds_ = glFinishTimeNanoseconds_;
  lastReportedGlFinishSamples_ = glFinishSamples_;
  maxGlFinishWindowNanoseconds_ = 0;
}

void DisplayWidget::setDmaBuf(UniqueFd fd, std::uint32_t width,
                              std::uint32_t height, std::uint32_t stride,
                              std::uint32_t fourcc, std::uint64_t modifier,
                              bool y0Top) {
  const auto bytesPerPixel = scanout::drmBytesPerPixel(fourcc);
  if (!fd || !bytesPerPixel ||
      !scanout::packedBufferSize(width, height, stride, *bytesPerPixel,
                                 scanout::MaxBufferBytes)) {
    showScanoutError(
        QStringLiteral("Rejected invalid QEMU DMA-BUF scanout. Check the "
                       "application log for format and layout details."));
    qWarning() << "Rejected invalid QEMU DMA-BUF format, dimensions, or stride"
               << fourcc << width << height << stride;
    return;
  }

  guestWidth_ = width;
  guestHeight_ = height;
  if (glReady_) {
    makeCurrent();
  }
  destroyBacking();
  backing_ = DmaBufBacking{std::move(fd), EGL_NO_IMAGE_KHR, width,    height,
                           stride,        fourcc,           modifier, y0Top};
  if (glReady_) {
    QString error;
    if (!importPendingDmaBuf(&error)) {
      showScanoutError(error + QStringLiteral(" (fourcc 0x%1, modifier 0x%2)")
                                   .arg(QString::number(fourcc, 16),
                                        QString::number(modifier, 16)));
    } else {
      clearScanoutError();
    }
    doneCurrent();
  }
  update();
}

void DisplayWidget::consumeDmaBufUpdate() {
  const auto consume = [this] {
    const auto now = std::chrono::steady_clock::now();
    ++dmaBufUpdateCalls_;
    if (dmaBufUpdateCalls_ == 1) {
      dmaBufMetricsWindowStart_ = now;
    }
    if (!firstDmaBufUpdate_) {
      firstDmaBufUpdate_ = now;
    }
    if (lastDmaBufUpdate_) {
      const auto interval = now - *lastDmaBufUpdate_;
      const auto frameBudget = std::chrono::microseconds(4167);
      if (interval < frameBudget) {
        ++dmaBufIntervalBuckets_[0];
      } else if (interval < frameBudget * 2) {
        ++dmaBufIntervalBuckets_[1];
      } else if (interval < frameBudget * 4) {
        ++dmaBufIntervalBuckets_[2];
      } else {
        ++dmaBufIntervalBuckets_[3];
      }
    }
    lastDmaBufUpdate_ = now;

    const auto *dma = std::get_if<DmaBufBacking>(&backing_);
    if (dma == nullptr || dma->image == EGL_NO_IMAGE_KHR || texture_ == 0) {
      const QString message =
          QStringLiteral("Cannot consume QEMU DMA-BUF update: no imported "
                         "framebuffer is available.");
      showScanoutError(message);
      throw std::runtime_error(message.toStdString());
    }

    if (!glReady_ || gl_ == nullptr || program_ == nullptr || !isValid()) {
      if (!isVisible() || (window() != nullptr && window()->isMinimized())) {
        return;
      }
      const QString message =
          QStringLiteral("Cannot consume QEMU DMA-BUF update: the OpenGL "
                         "widget is not ready.");
      showScanoutError(message);
      throw std::runtime_error(message.toStdString());
    }

    makeCurrent();
    if (QOpenGLContext::currentContext() != context()) {
      const QString message =
          QStringLiteral("Cannot make the DMA-BUF OpenGL context current.");
      showScanoutError(message);
      throw std::runtime_error(message.toStdString());
    }
    const std::clock_t cpuStart = std::clock();
    const bool rendered = dmaBufSnapshot_.capture(
        *gl_, QSize(static_cast<int>(dma->width), static_cast<int>(dma->height)),
        [this, dma] { return drawTexture(texture_, dma->y0Top); });
    const std::clock_t cpuEnd = std::clock();
    if (cpuStart != static_cast<std::clock_t>(-1) &&
        cpuEnd != static_cast<std::clock_t>(-1) && cpuEnd >= cpuStart) {
      const auto cpuNanoseconds = static_cast<std::uint64_t>(
          (static_cast<double>(cpuEnd - cpuStart) * 1.0e9) / CLOCKS_PER_SEC);
      paintCpuTimeNanoseconds_ += cpuNanoseconds;
      ++paintCpuSamples_;
    }
    // Finish reading QEMU's shared buffer before acknowledging the update.
    const auto finishStart = std::chrono::steady_clock::now();
    gl_->glFinish();
    const auto finishNanoseconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - finishStart)
            .count());
    glFinishTimeNanoseconds_ += finishNanoseconds;
    maxGlFinishWindowNanoseconds_ =
        std::max(maxGlFinishWindowNanoseconds_, finishNanoseconds);
    ++glFinishSamples_;
    if (rendered) {
      ++dmaBufUpdatesRendered_;
    }
    doneCurrent();
    reportDmaBufPerformance();
    if (!rendered) {
      const QString message =
          QStringLiteral("Could not capture an owned QEMU DMA-BUF snapshot.");
      showScanoutError(message);
      throw std::runtime_error(message.toStdString());
    }

    update();
  };

  if (QThread::currentThread() == thread()) {
    consume();
    return;
  }

  std::exception_ptr failure;
  const bool invoked = QMetaObject::invokeMethod(
      this,
      [&] {
        try {
          consume();
        } catch (...) {
          failure = std::current_exception();
        }
      },
      Qt::BlockingQueuedConnection);
  if (!invoked) {
    throw std::runtime_error(
        "Could not dispatch DMA-BUF update to the GUI thread");
  }
  if (failure) {
    std::rethrow_exception(failure);
  }
}

void DisplayWidget::setSoftwareScanout(std::uint32_t width,
                                       std::uint32_t height,
                                       std::uint32_t stride,
                                       std::uint32_t format, wire::Bytes data) {
  const auto imageFormat = softwareImageFormat(format);
  const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
  if (!imageFormat || !bytesPerPixel ||
      !scanout::packedBufferFits(width, height, stride, *bytesPerPixel,
                                 scanout::MaxBufferBytes, data.size())) {
    qWarning() << "Rejected invalid QEMU software scanout format or layout";
    return;
  }

  QImage view(reinterpret_cast<const uchar *>(data.data()),
              static_cast<int>(width), static_cast<int>(height),
              static_cast<int>(stride), *imageFormat);
  QImage image = view.copy();
  if (image.isNull()) {
    qWarning() << "Could not copy QEMU software scanout";
    return;
  }

  guestWidth_ = width;
  guestHeight_ = height;
  if (glReady_) {
    makeCurrent();
  }
  destroyBacking();
  backing_ = SoftwareBacking{std::move(image), true};
  clearScanoutError();
  if (glReady_) {
    doneCurrent();
  }
  update();
}

void DisplayWidget::updateSoftware(int x, int y, int width, int height,
                                   std::uint32_t stride, std::uint32_t format,
                                   wire::Bytes data) {
  auto *software = std::get_if<SoftwareBacking>(&backing_);
  const auto imageFormat = softwareImageFormat(format);
  const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
  if (software == nullptr || !imageFormat || !bytesPerPixel ||
      software->image.format() != *imageFormat ||
      !scanout::updateRegionFits(
          x, y, width, height,
          static_cast<std::uint32_t>(software->image.width()),
          static_cast<std::uint32_t>(software->image.height())) ||
      !scanout::packedBufferFits(
          static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
          stride, *bytesPerPixel, scanout::MaxBufferBytes, data.size())) {
    qWarning() << "Rejected invalid QEMU software update";
    return;
  }

  const std::size_t copyBytes =
      static_cast<std::size_t>(width) * *bytesPerPixel;
  const std::size_t destinationOffset =
      static_cast<std::size_t>(x) * *bytesPerPixel;
  for (int row = 0; row < height; ++row) {
    const std::size_t sourceOffset = static_cast<std::size_t>(row) * stride;
    std::memcpy(software->image.scanLine(y + row) + destinationOffset,
                data.data() + sourceOffset, copyBytes);
  }
  software->dirty = true;
  update();
}

void DisplayWidget::defineCursor(int width, int height, int hotX, int hotY,
                                 wire::Bytes data) {
  const std::uint64_t required =
      width > 0 && height > 0 ? static_cast<std::uint64_t>(width) *
                                    static_cast<std::uint64_t>(height) * 4U
                              : 0;
  if (required == 0 || required > data.size() ||
      required > 16ULL * 1024ULL * 1024ULL) {
    qWarning() << "Rejected invalid QEMU cursor image";
    return;
  }

  QImage image(reinterpret_cast<const uchar *>(data.data()), width, height,
               width * 4, QImage::Format_ARGB32);
  QPixmap pixmap = QPixmap::fromImage(image.copy());
  if (pixmap.isNull()) {
    return;
  }
  const qreal ratio = devicePixelRatioF();
  pixmap.setDevicePixelRatio(ratio);
  const int logicalHotX = std::clamp(
      static_cast<int>(std::lround(static_cast<qreal>(hotX) / ratio)), 0,
      std::max(0, static_cast<int>(std::ceil(width / ratio)) - 1));
  const int logicalHotY = std::clamp(
      static_cast<int>(std::lround(static_cast<qreal>(hotY) / ratio)), 0,
      std::max(0, static_cast<int>(std::ceil(height / ratio)) - 1));
  guestCursor_ = QCursor(pixmap, logicalHotX, logicalHotY);
  hasGuestCursor_ = true;
  if (guestCursorVisible_) {
    setCursor(guestCursor_);
  }
}

void DisplayWidget::destroyBacking() {
  dmaBufSnapshot_.reset();
  if (texture_ != 0) {
    if (gl_ != nullptr && context() != nullptr &&
        QOpenGLContext::currentContext() == context()) {
      gl_->glDeleteTextures(1, &texture_);
    }
    texture_ = 0;
  }
  if (auto *dma = std::get_if<DmaBufBacking>(&backing_)) {
    if (dma->image != EGL_NO_IMAGE_KHR && destroyImage_ != nullptr &&
        eglDisplay_ != EGL_NO_DISPLAY) {
      destroyImage_(eglDisplay_, dma->image);
      dma->image = EGL_NO_IMAGE_KHR;
    }
  }
  backing_ = NoBacking{};
}

bool DisplayWidget::importPendingDmaBuf(QString *error) {
  ++dmaBufImportAttempts_;
  const auto fail = [this, error](const QString &message) {
    ++dmaBufImportFailures_;
    *error = message;
    return false;
  };
  auto *dma = std::get_if<DmaBufBacking>(&backing_);
  if (dma == nullptr || !dma->fd) {
    return fail(QStringLiteral("DMA-BUF scanout descriptor is unavailable."));
  }
  if (eglDisplay_ == EGL_NO_DISPLAY || createImage_ == nullptr ||
      destroyImage_ == nullptr || imageTargetTexture_ == nullptr) {
    dma->fd.reset();
    return fail(QStringLiteral("Required EGL/GL DMA-BUF entry points are "
                               "unavailable."));
  }

  std::array<EGLint, 17> attributes{};
  std::size_t index = 0;
  const auto addAttribute = [&attributes, &index](EGLint key, EGLint value) {
    attributes[index++] = key;
    attributes[index++] = value;
  };
  addAttribute(EGL_WIDTH, static_cast<EGLint>(dma->width));
  addAttribute(EGL_HEIGHT, static_cast<EGLint>(dma->height));
  addAttribute(EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(dma->fourcc));
  addAttribute(EGL_DMA_BUF_PLANE0_FD_EXT, dma->fd.get());
  addAttribute(EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0);
  addAttribute(EGL_DMA_BUF_PLANE0_PITCH_EXT, static_cast<EGLint>(dma->stride));
  if (dma->modifier != DRM_FORMAT_MOD_INVALID) {
    addAttribute(EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                 static_cast<EGLint>(dma->modifier & 0xffffffffULL));
    addAttribute(EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                 static_cast<EGLint>(dma->modifier >> 32U));
  }
  attributes[index] = EGL_NONE;

  const EGLImageKHR image =
      createImage_(eglDisplay_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr,
                   attributes.data());
  dma->fd.reset();
  if (image == EGL_NO_IMAGE_KHR) {
    return fail(QStringLiteral("eglCreateImageKHR failed with EGL error 0x%1.")
                    .arg(QString::number(
                        static_cast<unsigned int>(eglGetError()), 16)));
  }

  dma->image = image;
  while (gl_->glGetError() != GL_NO_ERROR) {
  }
  gl_->glGenTextures(1, &texture_);
  if (texture_ == 0) {
    const GLenum glError = gl_->glGetError();
    destroyImage_(eglDisplay_, dma->image);
    dma->image = EGL_NO_IMAGE_KHR;
    return fail(QStringLiteral("glGenTextures failed with GL error 0x%1.")
                    .arg(QString::number(glError, 16)));
  }
  gl_->glBindTexture(GL_TEXTURE_2D, texture_);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  imageTargetTexture_(GL_TEXTURE_2D, reinterpret_cast<void *>(image));
  const GLenum glError = gl_->glGetError();
  if (glError != GL_NO_ERROR) {
    gl_->glDeleteTextures(1, &texture_);
    texture_ = 0;
    destroyImage_(eglDisplay_, dma->image);
    dma->image = EGL_NO_IMAGE_KHR;
    return fail(QStringLiteral("glEGLImageTargetTexture2DOES failed with GL "
                               "error 0x%1.")
                    .arg(QString::number(glError, 16)));
  }
  qInfo() << "Imported QEMU DMA-BUF scanout" << dma->width << "x" << dma->height
          << "fourcc" << dma->fourcc << "modifier" << dma->modifier;
  ++dmaBufImportSuccesses_;
  return true;
}

void DisplayWidget::scheduleResize() { resizeTimer_.start(); }

void DisplayWidget::submitUIInfo() {
  if (qemuClient_ == nullptr) {
    return;
  }

  const auto physicalWidth = static_cast<std::uint32_t>(
      std::lround(static_cast<double>(width()) * devicePixelRatioF()));
  const auto physicalHeight = static_cast<std::uint32_t>(
      std::lround(static_cast<double>(height()) * devicePixelRatioF()));
  if (physicalWidth < 64 || physicalHeight < 64 ||
      (physicalWidth == lastUiWidth_ && physicalHeight == lastUiHeight_)) {
    return;
  }

  try {
    qemuClient_->setUIInfo(physicalWidth, physicalHeight);
    lastUiWidth_ = physicalWidth;
    lastUiHeight_ = physicalHeight;
  } catch (const std::exception &error) {
    qWarning() << "Could not set QEMU display size:" << error.what();
  }
}

void DisplayWidget::sendPointerPosition(const QPointF &position) {
  if (qemuClient_ == nullptr) {
    return;
  }
  const std::uint32_t width =
      guestWidth_ == 0
          ? static_cast<std::uint32_t>(std::max(
                1,
                static_cast<int>(std::lround(
                    static_cast<double>(this->width()) * devicePixelRatioF()))))
          : guestWidth_;
  const std::uint32_t height =
      guestHeight_ == 0 ? static_cast<std::uint32_t>(std::max(
                              1, static_cast<int>(std::lround(
                                     static_cast<double>(this->height()) *
                                     devicePixelRatioF()))))
                        : guestHeight_;
  qemuClient_->sendMouseAbsolute(
      clampCoordinate(position.x(), this->width(), width),
      clampCoordinate(position.y(), this->height(), height));
}

void DisplayWidget::sendWheelButton(std::uint32_t button) {
  if (qemuClient_ != nullptr) {
    qemuClient_->sendMouseButton(button, true);
    qemuClient_->sendMouseButton(button, false);
  }
}

void DisplayWidget::sendGestures(
    const std::vector<wire::TouchGesture> &gestures) {
  if (bridgeClient_ == nullptr) {
    gestures_.onFocusLost();
    pinchScale_ = 1.0F;
    pinchActive_ = false;
    gestureHeartbeatTimer_.stop();
    return;
  }
  for (const auto &gesture : gestures) {
    if (!bridgeClient_->sendGesture(gesture)) {
      gestures_.onFocusLost();
      pinchScale_ = 1.0F;
      pinchActive_ = false;
      gestureHeartbeatTimer_.stop();
      return;
    }
  }
  if (gestures_.active()) {
    gestureHeartbeatTimer_.start();
  } else {
    gestureHeartbeatTimer_.stop();
  }
}

std::optional<QImage::Format>
DisplayWidget::softwareImageFormat(std::uint32_t pixmanFormat) {
  if (pixmanFormat == PIXMAN_a8r8g8b8) {
    return QImage::Format_ARGB32;
  }
  if (pixmanFormat == PIXMAN_x8r8g8b8) {
    return QImage::Format_RGB32;
  }
  return std::nullopt;
}

} // namespace vqt
