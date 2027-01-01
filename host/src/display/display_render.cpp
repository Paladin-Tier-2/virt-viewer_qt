#include "display/display_widget.hpp"
#include "display/frame_trace.hpp"
#include "display/fullscreen_texture_renderer.hpp"
#include "display/scanout.hpp"

#include <QDebug>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QRect>
#include <QThread>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <exception>
#include <libdrm/drm_fourcc.h>
#include <pixman.h>
#include <stdexcept>
#include <utility>

namespace vqt {

namespace {
constexpr auto MetricsWindow = std::chrono::seconds(10);
// Diagnostic histogram bins use a nominal 240 Hz frame period.
constexpr auto MetricsFrameBudget = std::chrono::microseconds(4167);
} // namespace

void DisplayWidget::initializeGL() {
    gl_ = context()->functions();
    gl_->initializeOpenGLFunctions();
    framebufferSize_ = {};
    presenter_.discardGlHandle();
    presenter_.reset();
    dmaBufSnapshot_.reset();

    QString rendererError;
    if (!renderer_->initialize(context(), &rendererError)) {
        qWarning().noquote() << "Could not initialize display renderer:" << rendererError;
        return;
    }

    eglDisplay_ = eglGetCurrentDisplay();
    frameFence_.initialize(eglDisplay_);
    createImage_ =
        reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    destroyImage_ =
        reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    imageTargetTexture_ = reinterpret_cast<ImageTargetTexture>(
        context()->getProcAddress("glEGLImageTargetTexture2DOES"));
    glReady_ = true;
    if (std::holds_alternative<DmaBufBacking>(backing_)) {
        QString error;
        if (!importDmaBuf(std::get<DmaBufBacking>(backing_), &error)) {
            showScanoutError(error);
        }
    }
}

void DisplayWidget::paintGL() {
    if (!glReady_ || gl_ == nullptr || !renderer_->isReady()) {
        return;
    }

    if (auto *software = std::get_if<SoftwareBacking>(&backing_)) {
        if (software->dirty) {
            const bool gles   = context()->isOpenGLES();
            const bool create = softwareTexture_ == 0;
            if (create) gl_->glGenTextures(1, &softwareTexture_);
            gl_->glBindTexture(GL_TEXTURE_2D, softwareTexture_);
            if (create) {
                gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                // GLES 3 accepts RGBA uploads. Read QEMU's BGRA bytes in the right order.
                if (gles) {
                    gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
                    gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
                }
            }
            gl_->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            gl_->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, software->image.width(),
                              software->image.height(), 0, gles ? GL_RGBA : GL_BGRA,
                              GL_UNSIGNED_BYTE, software->image.constBits());
            software->dirty = false;
        }
    }

    const bool isSoftware       = std::holds_alternative<SoftwareBacking>(backing_);
    const GLuint presentTexture = isSoftware ? softwareTexture_ : dmaBufSnapshot_.texture();
    const QSize viewportPx =
        framebufferSize_.isEmpty() ? size() * devicePixelRatioF() : framebufferSize_;

    // The Qt repaint path must never sample QEMU's shared DMA-BUF.
    if (!dmaBufSnapshot_.inWidget() && !drawTexture(presentTexture, true)) {
        presenter_.paintOverlay(*gl_, *renderer_, viewportPx, devicePixelRatioF());
        return;
    }
    presenter_.paintOverlay(*gl_, *renderer_, viewportPx, devicePixelRatioF());
    ++metrics_.paintedFrames;
    if (isSoftware) {
        ++metrics_.paintedSoftwareFrames;
        if (!metrics_.firstSoftwareFrameLogged) {
            metrics_.firstSoftwareFrameLogged = true;
            qInfo() << "Rendered first QEMU software frame" << guestWidth_ << "x" << guestHeight_;
        }
    } else if (dmaBufSnapshot_.inWidget() || presentTexture) {
        presenter_.painted();
        ++metrics_.paintedDmaBufFrames;
        if (!metrics_.firstDmaBufFrameLogged) {
            metrics_.firstDmaBufFrameLogged = true;
            qInfo() << "Rendered first QEMU DMA-BUF snapshot" << guestWidth_ << "x" << guestHeight_;
        }
    }
}

bool DisplayWidget::drawTexture(GLuint texture, bool y0Top) {
    return renderer_->render(texture, y0Top);
}

void DisplayWidget::reportDmaBufPerformance() {
    using Clock    = std::chrono::steady_clock;
    const auto now = Clock::now();
    const auto windowNanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - metrics_.windowStart).count();
    if (windowNanoseconds <
        std::chrono::duration_cast<std::chrono::nanoseconds>(MetricsWindow).count()) {
        return;
    }

    const double seconds       = static_cast<double>(windowNanoseconds) / 1.0e9;
    const auto updateCalls     = metrics_.updateCalls - metrics_.lastReportedUpdateCalls;
    const auto renderedUpdates = metrics_.updatesRendered - metrics_.lastReportedUpdatesRendered;
    const auto paintCpuTime    = metrics_.paintCpuTimeNs - metrics_.lastReportedPaintCpuTimeNs;
    const auto paintCpuSamples = metrics_.paintCpuSamples - metrics_.lastReportedPaintCpuSamples;
    const auto submissionTime  = metrics_.submissionTimeNs - metrics_.lastReportedSubmissionTimeNs;
    const auto submissionSamples =
        metrics_.submissionSamples - metrics_.lastReportedSubmissionSamples;
    qInfo() << "DMA-BUF window:" << updateCalls << "updates at"
            << static_cast<double>(updateCalls) / seconds << "Hz;" << renderedUpdates
            << "captures; mean snapshot CPU"
            << (paintCpuSamples == 0 ? 0.0
                                     : static_cast<double>(paintCpuTime) /
                                           static_cast<double>(paintCpuSamples) / 1.0e6)
            << "ms; mean/max GPU submission"
            << (submissionSamples == 0 ? 0.0
                                       : static_cast<double>(submissionTime) /
                                             static_cast<double>(submissionSamples) / 1.0e6)
            << "/" << static_cast<double>(metrics_.maxSubmissionWindowNs) / 1.0e6 << "ms";

    metrics_.windowStart                   = now;
    metrics_.lastReportedUpdateCalls       = metrics_.updateCalls;
    metrics_.lastReportedUpdatesRendered   = metrics_.updatesRendered;
    metrics_.lastReportedPaintCpuTimeNs    = metrics_.paintCpuTimeNs;
    metrics_.lastReportedPaintCpuSamples   = metrics_.paintCpuSamples;
    metrics_.lastReportedSubmissionTimeNs  = metrics_.submissionTimeNs;
    metrics_.lastReportedSubmissionSamples = metrics_.submissionSamples;
    metrics_.maxSubmissionWindowNs         = 0;
}

void DisplayWidget::setDmaBuf(UniqueFd fd, const DmaBufLayout &layout) {
    const auto [fourcc, modifier] = layout.format;
    const auto width = layout.width, height = layout.height, stride = layout.stride;
    const auto bytesPerPixel = scanout::drmBytesPerPixel(fourcc);
    if (!fd || !bytesPerPixel ||
        !scanout::packedBufferSize(width, height, stride, *bytesPerPixel,
                                   scanout::MaxBufferBytes)) {
        showScanoutError(QStringLiteral("Rejected invalid QEMU DMA-BUF scanout. Check the "
                                        "application log for format and layout details."));
        qWarning() << "Rejected invalid QEMU DMA-BUF format, dimensions, or stride" << fourcc
                   << width << height << stride;
        return;
    }

    guestWidth_  = width;
    guestHeight_ = height;
    if (glReady_) {
        makeCurrent();
    }
    // Windows can flip the scanout for every frame. This only changes the
    // source of the next capture. Keep painting our last completed image until
    // the producer actually updates the new buffer.
    releaseSource();
    backing_ = DmaBufBacking{std::move(fd), layout};
    if (glReady_) {
        QString error;
        if (!importDmaBuf(std::get<DmaBufBacking>(backing_), &error)) {
            showScanoutError(error +
                             QStringLiteral(" (fourcc 0x%1, modifier 0x%2)")
                                 .arg(QString::number(fourcc, 16), QString::number(modifier, 16)));
        } else {
            clearScanoutError();
        }
        doneCurrent();
    }
}

UniqueFd DisplayWidget::consumeDmaBufUpdate(const FrameDamage &damage) {
    if (QThread::currentThread() == thread()) {
        return consumeDmaBufUpdateOnGuiThread(damage);
    }

    UniqueFd fence;
    std::exception_ptr failure;
    const bool invoked = QMetaObject::invokeMethod(this, [&] {
        try {
            fence = consumeDmaBufUpdateOnGuiThread(damage);
        } catch (...) {
            failure = std::current_exception();
        }
    }, Qt::BlockingQueuedConnection);
    if (!invoked) {
        throw std::runtime_error("Could not dispatch DMA-BUF update to the GUI thread");
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    return fence;
}

UniqueFd DisplayWidget::consumeDmaBufUpdateOnGuiThread(const FrameDamage &damage) {
    const auto now = std::chrono::steady_clock::now();
    ++metrics_.updateCalls;
    if (metrics_.updateCalls == 1) {
        metrics_.windowStart = now;
    }
    if (!metrics_.firstUpdate) {
        metrics_.firstUpdate = now;
    }
    if (metrics_.lastUpdate) {
        const auto interval = now - *metrics_.lastUpdate;
        if (interval < MetricsFrameBudget) {
            ++metrics_.intervalBuckets[0];
        } else if (interval < MetricsFrameBudget * 2) {
            ++metrics_.intervalBuckets[1];
        } else if (interval < MetricsFrameBudget * 4) {
            ++metrics_.intervalBuckets[2];
        } else {
            ++metrics_.intervalBuckets[3];
        }
    }
    metrics_.lastUpdate = now;

    if (!glReady_ || gl_ == nullptr || !renderer_->isReady() || !isValid()) {
        if (!isVisible() || (window() != nullptr && window()->isMinimized())) {
            return UniqueFd{};
        }
        const QString message = QStringLiteral("Cannot consume QEMU DMA-BUF update: the OpenGL "
                                               "widget is not ready.");
        showScanoutError(message);
        throw std::runtime_error(message.toStdString());
    }

    makeCurrent();
    if (QOpenGLContext::currentContext() != context()) {
        const QString message = QStringLiteral("Cannot make the DMA-BUF OpenGL context current.");
        showScanoutError(message);
        throw std::runtime_error(message.toStdString());
    }

    auto *dma = std::get_if<DmaBufBacking>(&backing_);
    if (damage.bufferId) {
        auto entry = buffers_.find(damage.bufferId);
        if (entry == buffers_.end()) {
            doneCurrent();
            throw std::runtime_error("Missing registered DMA-BUF");
        }
        dma = &entry->second;
        if (activeBuffer_ != damage.bufferId) {
            releaseSource();
            activeBuffer_ = damage.bufferId;
            guestWidth_   = dma->layout.width;
            guestHeight_  = dma->layout.height;
            // A different producer buffer need not share the previous contents.
            dma->firstUpdate = true;
        }
    }
    if (dma == nullptr || dma->image == EGL_NO_IMAGE_KHR || !dma->texture) {
        doneCurrent();
        const QString message = QStringLiteral("Cannot consume QEMU DMA-BUF update: no imported "
                                               "framebuffer is available.");
        showScanoutError(message);
        throw std::runtime_error(message.toStdString());
    }

    const std::clock_t cpuStart = std::clock();
    const QSize scanout(static_cast<int>(dma->layout.width), static_cast<int>(dma->layout.height));
    // At 1:1 physical resolution Qt's retained color buffer can itself be
    // the snapshot. Keep an offscreen snapshot while the GL HUD is active so
    // partial damage updates never smear or double-blend the overlay.
    const bool exact = framebufferSize_ == scanout;
    const GLuint target =
        exact && updateBehavior() == PartialUpdate && !presenter_.overlayVisible()
            ? defaultFramebufferObject()
            : 0;
    const bool partial = !dma->firstUpdate && !damage.full &&
                         (dmaBufSnapshot_.inWidget() || dmaBufSnapshot_.texture() != 0);
    const bool rendered       = dmaBufSnapshot_.capture(*gl_, scanout, [this, dma] {
        return renderer_->render(dma->texture, dma->layout.y0Top, renderer_->dmaBufTarget());
    }, partial ? QRect(damage.x, damage.y, damage.width, damage.height) : QRect(), target);
    const std::clock_t cpuEnd = std::clock();
    if (cpuStart != static_cast<std::clock_t>(-1) && cpuEnd != static_cast<std::clock_t>(-1) &&
        cpuEnd >= cpuStart) {
        const auto cpuNanoseconds = static_cast<std::uint64_t>(
            (static_cast<double>(cpuEnd - cpuStart) * 1.0e9) / CLOCKS_PER_SEC);
        metrics_.paintCpuTimeNs += cpuNanoseconds;
        ++metrics_.paintCpuSamples;
    }

    // Finish reading QEMU's shared buffer before acknowledging the update.
    UniqueFd fence;
    const auto submitStart = std::chrono::steady_clock::now();
    if (rendered) {
        fence = frameFence_.submit(*gl_);
        if (fence) {
            ++metrics_.exportedFences;
        }
    } else {
        gl_->glFinish();
    }
    const auto submitNanoseconds =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - submitStart)
                                       .count());
    metrics_.submissionTimeNs += submitNanoseconds;
    metrics_.maxSubmissionWindowNs = std::max(metrics_.maxSubmissionWindowNs, submitNanoseconds);
    ++metrics_.submissionSamples;
    if (rendered) {
        dma->firstUpdate = false;
        ++metrics_.updatesRendered;
    }

    doneCurrent();
    reportDmaBufPerformance();
    if (!rendered) {
        const QString message = QStringLiteral("Could not capture an owned QEMU DMA-BUF snapshot.");
        showScanoutError(message);
        throw std::runtime_error(message.toStdString());
    }

    traceFrame(damage.id, "captured", bool(fence), target != 0);
    presenter_.captured(damage.id, partial);
    return fence;
}

void DisplayWidget::setSoftwareScanout(std::uint32_t width, std::uint32_t height,
                                       std::uint32_t stride, std::uint32_t format,
                                       wire::Bytes data) {
    const auto imageFormat   = softwareImageFormat(format);
    const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
    if (!imageFormat || !bytesPerPixel ||
        !scanout::packedBufferFits(width, height, stride, *bytesPerPixel, scanout::MaxBufferBytes,
                                   data.size())) {
        qWarning() << "Rejected invalid QEMU software scanout format or layout";
        return;
    }

    QImage view(reinterpret_cast<const uchar *>(data.data()), static_cast<int>(width),
                static_cast<int>(height), static_cast<int>(stride), *imageFormat);
    QImage image = view.copy();
    if (image.isNull()) {
        qWarning() << "Could not copy QEMU software scanout";
        return;
    }

    guestWidth_  = width;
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

void DisplayWidget::updateSoftware(int x, int y, int width, int height, std::uint32_t stride,
                                   std::uint32_t format, wire::Bytes data) {
    auto *software           = std::get_if<SoftwareBacking>(&backing_);
    const auto imageFormat   = softwareImageFormat(format);
    const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
    if (software == nullptr || !imageFormat || !bytesPerPixel ||
        software->image.format() != *imageFormat ||
        !scanout::updateRegionFits(x, y, width, height,
                                   static_cast<std::uint32_t>(software->image.width()),
                                   static_cast<std::uint32_t>(software->image.height())) ||
        !scanout::packedBufferFits(static_cast<std::uint32_t>(width),
                                   static_cast<std::uint32_t>(height), stride, *bytesPerPixel,
                                   scanout::MaxBufferBytes, data.size())) {
        qWarning() << "Rejected invalid QEMU software update";
        return;
    }

    const std::size_t copyBytes         = static_cast<std::size_t>(width) * *bytesPerPixel;
    const std::size_t destinationOffset = static_cast<std::size_t>(x) * *bytesPerPixel;
    for (int row = 0; row < height; ++row) {
        const std::size_t sourceOffset = static_cast<std::size_t>(row) * stride;
        std::memcpy(software->image.scanLine(y + row) + destinationOffset,
                    data.data() + sourceOffset, copyBytes);
    }
    software->dirty = true;
    update();
}

void DisplayWidget::destroyBacking() {
    presenter_.reset();
    dmaBufSnapshot_.reset();
    releaseSource();
}

void DisplayWidget::releaseSource() {
    if (softwareTexture_ != 0) {
        if (gl_ != nullptr && context() != nullptr &&
            QOpenGLContext::currentContext() == context()) {
            gl_->glDeleteTextures(1, &softwareTexture_);
        }
        softwareTexture_ = 0;
    }
    if (auto *dma = std::get_if<DmaBufBacking>(&backing_)) releaseDmaBuf(*dma);
    backing_      = NoBacking{};
    activeBuffer_ = 0;
}

void DisplayWidget::releaseDmaBuf(DmaBufBacking &dma) {
    if (dma.texture && gl_ && context() && QOpenGLContext::currentContext() == context())
        gl_->glDeleteTextures(1, &dma.texture);
    if (dma.image != EGL_NO_IMAGE_KHR && destroyImage_ && eglDisplay_ != EGL_NO_DISPLAY)
        destroyImage_(eglDisplay_, dma.image);
    dma.texture = 0;
    dma.image   = EGL_NO_IMAGE_KHR;
}

bool DisplayWidget::importDmaBuf(DmaBufBacking &dma, QString *error) {
    ++metrics_.importAttempts;
    const auto fail = [this, error](const QString &message) {
        ++metrics_.importFailures;
        *error = message;
        return false;
    };
    if (!dma.fd) {
        return fail(QStringLiteral("DMA-BUF scanout descriptor is unavailable."));
    }
    if (eglDisplay_ == EGL_NO_DISPLAY || createImage_ == nullptr || destroyImage_ == nullptr ||
        imageTargetTexture_ == nullptr) {
        dma.fd.reset();
        return fail(QStringLiteral("Required EGL/GL DMA-BUF entry points are "
                                   "unavailable."));
    }

    std::array<EGLint, 17> attributes{};
    std::size_t index       = 0;
    const auto addAttribute = [&attributes, &index](EGLint key, EGLint value) {
        attributes[index++] = key;
        attributes[index++] = value;
    };
    addAttribute(EGL_WIDTH, static_cast<EGLint>(dma.layout.width));
    addAttribute(EGL_HEIGHT, static_cast<EGLint>(dma.layout.height));
    addAttribute(EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(dma.layout.format.fourcc));
    addAttribute(EGL_DMA_BUF_PLANE0_FD_EXT, dma.fd.get());
    addAttribute(EGL_DMA_BUF_PLANE0_OFFSET_EXT, static_cast<EGLint>(dma.layout.offset));
    addAttribute(EGL_DMA_BUF_PLANE0_PITCH_EXT, static_cast<EGLint>(dma.layout.stride));
    if (dma.layout.format.modifier != DRM_FORMAT_MOD_INVALID) {
        addAttribute(EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                     static_cast<EGLint>(dma.layout.format.modifier & 0xffffffffULL));
        addAttribute(EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                     static_cast<EGLint>(dma.layout.format.modifier >> 32U));
    }
    attributes[index] = EGL_NONE;

    const EGLImageKHR image = createImage_(eglDisplay_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                                           nullptr, attributes.data());
    dma.fd.reset();
    if (image == EGL_NO_IMAGE_KHR) {
        return fail(QStringLiteral("eglCreateImageKHR failed with EGL error 0x%1.")
                        .arg(QString::number(static_cast<unsigned int>(eglGetError()), 16)));
    }

    dma.image = image;
    while (gl_->glGetError() != GL_NO_ERROR) {
    }
    gl_->glGenTextures(1, &dma.texture);
    if (dma.texture == 0) {
        const GLenum glError = gl_->glGetError();
        destroyImage_(eglDisplay_, dma.image);
        dma.image = EGL_NO_IMAGE_KHR;
        return fail(QStringLiteral("glGenTextures failed with GL error 0x%1.")
                        .arg(QString::number(glError, 16)));
    }

    const GLenum target = renderer_->dmaBufTarget();
    gl_->glBindTexture(target, dma.texture);
    gl_->glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_->glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_->glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_->glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    imageTargetTexture_(target, reinterpret_cast<void *>(image));
    const GLenum glError = gl_->glGetError();
    if (glError != GL_NO_ERROR) {
        gl_->glDeleteTextures(1, &dma.texture);
        dma.texture = 0;
        destroyImage_(eglDisplay_, dma.image);
        dma.image = EGL_NO_IMAGE_KHR;
        return fail(QStringLiteral("glEGLImageTargetTexture2DOES failed with GL "
                                   "error 0x%1.")
                        .arg(QString::number(glError, 16)));
    }

    if (!metrics_.importSuccesses) {
        qInfo() << "Imported QEMU DMA-BUF scanout" << dma.layout.width << "x" << dma.layout.height
                << "fourcc" << dma.layout.format.fourcc << "modifier" << dma.layout.format.modifier;
    }
    ++metrics_.importSuccesses;
    return true;
}

std::optional<QImage::Format> DisplayWidget::softwareImageFormat(std::uint32_t pixmanFormat) {
    if (pixmanFormat == PIXMAN_a8r8g8b8) {
        return QImage::Format_ARGB32;
    }
    if (pixmanFormat == PIXMAN_x8r8g8b8) {
        return QImage::Format_RGB32;
    }
    return std::nullopt;
}

} // namespace vqt
