#include "display_widget.hpp"

#include <QDebug>
#include <QEvent>
#include <QFocusEvent>
#include <QInputDevice>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLShader>
#include <QPixmap>
#include <QRect>
#include <QResizeEvent>
#include <QWheelEvent>

#include <libdrm/drm_fourcc.h>
#include <pixman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace vqt {
namespace {

constexpr std::uint32_t MaxDimension = 32768;
constexpr std::uint64_t MaxImageBytes = 256ULL * 1024ULL * 1024ULL;

bool validImageSize(std::uint32_t width, std::uint32_t height) {
  return width > 0 && height > 0 && width <= MaxDimension &&
         height <= MaxDimension;
}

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

bool validDmaBufLayout(std::uint32_t width, std::uint32_t height,
                       std::uint32_t stride) {
  if (!validImageSize(width, height) || stride < width ||
      stride > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  return static_cast<std::uint64_t>(stride) * height <= MaxImageBytes;
}

} // namespace

DisplayWidget::DisplayWidget(QWidget *parent) : QOpenGLWidget(parent) {
  setFocusPolicy(Qt::StrongFocus);
  setMouseTracking(true);
  setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
  resizeTimer_.setSingleShot(true);
  resizeTimer_.setInterval(120);
  connect(&resizeTimer_, &QTimer::timeout, this, &DisplayWidget::submitUIInfo);
}

DisplayWidget::~DisplayWidget() {
  resizeTimer_.stop();
  if (glReady_ && context() != nullptr && isValid()) {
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

QemuDisplayCallbacks DisplayWidget::listenerCallbacks() {
  return {
      [this](int fd, std::uint32_t width, std::uint32_t height,
             std::uint32_t stride, std::uint32_t fourcc, std::uint64_t modifier,
             bool y0Top) {
        setDmaBuf(fd, width, height, stride, fourcc, modifier, y0Top);
      },
      [this] { update(); },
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

void DisplayWidget::setFullscreenToggleHandler(std::function<void()> handler) {
  fullscreenToggleHandler_ = std::move(handler);
}

void DisplayWidget::initializeGL() {
  gl_ = context()->functions();
  gl_->initializeOpenGLFunctions();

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
  if (std::holds_alternative<DmaBufBacking>(backing_) &&
      !importPendingDmaBuf()) {
    qWarning() << "Could not import QEMU DMA-BUF scanout";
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

  if (texture_ == 0) {
    return;
  }

  bool y0Top = true;
  if (const auto *dma = std::get_if<DmaBufBacking>(&backing_)) {
    if (dma->image == EGL_NO_IMAGE_KHR) {
      return;
    }
    y0Top = dma->y0Top;
  }

  const float topV = y0Top ? 0.0F : 1.0F;
  const float bottomV = y0Top ? 1.0F : 0.0F;
  const std::array<Vertex, 4> vertices{{
      {-1.0F, -1.0F, 0.0F, bottomV},
      {1.0F, -1.0F, 1.0F, bottomV},
      {-1.0F, 1.0F, 0.0F, topV},
      {1.0F, 1.0F, 1.0F, topV},
  }};

  vertexArrayObject_.bind();
  program_->bind();
  vertexBuffer_.bind();
  vertexBuffer_.write(0, vertices.data(), static_cast<int>(sizeof(vertices)));
  program_->enableAttributeArray(0);
  program_->setAttributeBuffer(0, GL_FLOAT, offsetof(Vertex, x), 2,
                               sizeof(Vertex));
  program_->enableAttributeArray(1);
  program_->setAttributeBuffer(1, GL_FLOAT, offsetof(Vertex, u), 2,
                               sizeof(Vertex));
  program_->setUniformValue("sourceTexture", 0);

  gl_->glActiveTexture(GL_TEXTURE0);
  gl_->glBindTexture(GL_TEXTURE_2D, texture_);
  gl_->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

  vertexBuffer_.release();
  vertexArrayObject_.release();
  program_->release();
}

void DisplayWidget::resizeEvent(QResizeEvent *event) {
  QOpenGLWidget::resizeEvent(event);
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
  gestures_.onFocusLost();
  QOpenGLWidget::focusOutEvent(event);
}

bool DisplayWidget::event(QEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  if (event->type() == QEvent::DevicePixelRatioChange) {
    scheduleResize();
  }
#endif
  return QOpenGLWidget::event(event);
}

void DisplayWidget::setDmaBuf(int fd, std::uint32_t width, std::uint32_t height,
                              std::uint32_t stride, std::uint32_t fourcc,
                              std::uint64_t modifier, bool y0Top) {
  if (fd < 0 || !validDmaBufLayout(width, height, stride)) {
    if (fd >= 0) {
      ::close(fd);
    }
    qWarning() << "Rejected invalid QEMU DMA-BUF scanout dimensions or stride";
    return;
  }

  guestWidth_ = width;
  guestHeight_ = height;
  if (glReady_) {
    makeCurrent();
  }
  destroyBacking();
  backing_ = DmaBufBacking{fd,     EGL_NO_IMAGE_KHR, width,    height,
                           stride, fourcc,           modifier, y0Top};
  if (glReady_) {
    if (!importPendingDmaBuf()) {
      qWarning() << "Could not import QEMU DMA-BUF scanout" << fourcc
                 << modifier;
    }
    doneCurrent();
  }
  update();
}

void DisplayWidget::setSoftwareScanout(std::uint32_t width,
                                       std::uint32_t height,
                                       std::uint32_t stride,
                                       std::uint32_t format, wire::Bytes data) {
  const auto imageFormat = softwareImageFormat(format);
  const std::uint64_t required = static_cast<std::uint64_t>(stride) * height;
  if (!validImageSize(width, height) || stride < width * 4U ||
      stride > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
      required > MaxImageBytes || required > data.size() || !imageFormat) {
    qWarning() << "Rejected invalid QEMU software scanout";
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
  const std::uint64_t required =
      static_cast<std::uint64_t>(stride) *
      static_cast<std::uint32_t>(std::max(height, 0));
  if (software == nullptr || !imageFormat ||
      software->image.format() != *imageFormat || width <= 0 || height <= 0 ||
      stride < static_cast<std::uint32_t>(width) * 4U ||
      required > MaxImageBytes || required > data.size()) {
    return;
  }

  const std::int64_t left = std::max<std::int64_t>(0, x);
  const std::int64_t top = std::max<std::int64_t>(0, y);
  const std::int64_t right = std::min<std::int64_t>(
      software->image.width(), static_cast<std::int64_t>(x) + width);
  const std::int64_t bottom = std::min<std::int64_t>(
      software->image.height(), static_cast<std::int64_t>(y) + height);
  if (left >= right || top >= bottom) {
    return;
  }

  const std::size_t copyBytes = static_cast<std::size_t>(right - left) * 4U;
  for (std::int64_t row = top; row < bottom; ++row) {
    const std::size_t sourceOffset =
        static_cast<std::size_t>(row - y) * stride +
        static_cast<std::size_t>(left - x) * 4U;
    std::memcpy(software->image.scanLine(static_cast<int>(row)) + left * 4,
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
  if (texture_ != 0 && gl_ != nullptr) {
    gl_->glDeleteTextures(1, &texture_);
    texture_ = 0;
  }
  if (auto *dma = std::get_if<DmaBufBacking>(&backing_)) {
    if (dma->fd >= 0) {
      ::close(dma->fd);
      dma->fd = -1;
    }
    if (dma->image != EGL_NO_IMAGE_KHR && destroyImage_ != nullptr &&
        eglDisplay_ != EGL_NO_DISPLAY) {
      destroyImage_(eglDisplay_, dma->image);
      dma->image = EGL_NO_IMAGE_KHR;
    }
  }
  backing_ = NoBacking{};
}

bool DisplayWidget::importPendingDmaBuf() {
  auto *dma = std::get_if<DmaBufBacking>(&backing_);
  if (dma == nullptr || dma->fd < 0) {
    return false;
  }
  if (eglDisplay_ == EGL_NO_DISPLAY || createImage_ == nullptr ||
      destroyImage_ == nullptr || imageTargetTexture_ == nullptr) {
    ::close(dma->fd);
    dma->fd = -1;
    return false;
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
  addAttribute(EGL_DMA_BUF_PLANE0_FD_EXT, dma->fd);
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
  ::close(dma->fd);
  dma->fd = -1;
  if (image == EGL_NO_IMAGE_KHR) {
    return false;
  }

  dma->image = image;
  gl_->glGenTextures(1, &texture_);
  gl_->glBindTexture(GL_TEXTURE_2D, texture_);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  while (gl_->glGetError() != GL_NO_ERROR) {
  }
  imageTargetTexture_(GL_TEXTURE_2D, reinterpret_cast<void *>(image));
  if (gl_->glGetError() != GL_NO_ERROR) {
    gl_->glDeleteTextures(1, &texture_);
    texture_ = 0;
    destroyImage_(eglDisplay_, dma->image);
    dma->image = EGL_NO_IMAGE_KHR;
    return false;
  }
  qInfo() << "Imported QEMU DMA-BUF scanout" << dma->width << "x" << dma->height
          << "fourcc" << dma->fourcc << "modifier" << dma->modifier;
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
