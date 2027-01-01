#pragma once

#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QString>

#include <memory>

namespace vqt {

QSurfaceFormat viewerSurfaceFormat(bool useGles);

class FullscreenTextureRenderer final {
  public:
    bool initialize(QOpenGLContext *context, QString *error);
    bool isReady() const noexcept;
    GLenum dmaBufTarget() const noexcept;
    bool render(unsigned int texture, bool y0Top, GLenum target = GL_TEXTURE_2D);
    bool renderOverlay(unsigned int texture, float leftNdc, float bottomNdc, float rightNdc,
                       float topNdc);
    void release() noexcept;

  private:
    QOpenGLFunctions *gl_ = nullptr;
    std::unique_ptr<QOpenGLShaderProgram> program_;
    std::unique_ptr<QOpenGLShaderProgram> externalProgram_;
    std::unique_ptr<QOpenGLShaderProgram> overlayProgram_;
    QOpenGLVertexArrayObject vertexArrayObject_;
    bool ready_ = false;
};

} // namespace vqt
