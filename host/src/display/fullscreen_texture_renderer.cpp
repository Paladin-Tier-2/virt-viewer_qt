#include "display/fullscreen_texture_renderer.hpp"

#include <QOpenGLShader>

namespace vqt {

QSurfaceFormat viewerSurfaceFormat(bool useGles) {
    QSurfaceFormat format;
    if (useGles) {
        format.setRenderableType(QSurfaceFormat::OpenGLES);
        format.setVersion(3, 0);
    } else {
        format.setRenderableType(QSurfaceFormat::OpenGL);
        format.setVersion(3, 3);
        format.setProfile(QSurfaceFormat::CoreProfile);
    }
    // QEMU paces updates. Waiting for a swap here stalls input and fence dispatch.
    format.setSwapInterval(0);
    return format;
}

GLenum FullscreenTextureRenderer::dmaBufTarget() const noexcept {
    constexpr GLenum TextureExternalOes = 0x8D65; // GL_TEXTURE_EXTERNAL_OES in GLES headers
    return externalProgram_ ? TextureExternalOes : GL_TEXTURE_2D;
}

bool FullscreenTextureRenderer::initialize(QOpenGLContext *context, QString *error) {
    if (context == nullptr || error == nullptr) {
        return false;
    }

    gl_ = context->functions();
    if (gl_ == nullptr) {
        *error = QStringLiteral("The OpenGL context exposes no function table.");
        return false;
    }
    gl_->initializeOpenGLFunctions();

    const bool gles = context->isOpenGLES();
    const QByteArray version =
        gles ? "#version 300 es\nprecision highp float;\n" : "#version 330 core\n";
    constexpr char VertexShader[]   = R"glsl(
uniform int y0Top;
out vec2 textureCoordinate;
void main()
{
    vec2 position;
    if (gl_VertexID == 0) {
        position = vec2(-1.0, -1.0);
    } else if (gl_VertexID == 1) {
        position = vec2(3.0, -1.0);
    } else {
        position = vec2(-1.0, 3.0);
    }

    vec2 uv = position * 0.5 + vec2(0.5);
    if (y0Top == 0) {
        uv.y = 1.0 - uv.y;
    }

    gl_Position = vec4(position, 0.0, 1.0);
    textureCoordinate = uv;
}
)glsl";
    constexpr char FragmentShader[] = R"glsl(
in vec2 textureCoordinate;
uniform SourceSampler sourceTexture;
out vec4 fragmentColor;
void main()
{
    vec4 color = texture(sourceTexture, textureCoordinate);
    fragmentColor = vec4(color.rgb, 1.0);
}
)glsl";

    auto build = [&](auto &program, const QByteArray &vertex, const QByteArray &fragment) {
        program = std::make_unique<QOpenGLShaderProgram>();
        if (program->addShaderFromSourceCode(QOpenGLShader::Vertex, version + vertex) &&
            program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) && program->link())
            return true;
        *error = program->log();
        release();
        return false;
    };

    if (!build(program_, VertexShader,
               version + "#define SourceSampler sampler2D\n" + FragmentShader))
        return false;

    // NVIDIA exposes linear DMA-BUFs only as external images. Qt-owned
    // snapshots and the overlay remain ordinary 2D textures.
    if (gles) {
        constexpr char External[] = "#version 300 es\n"
                                    "#extension GL_OES_EGL_image_external_essl3 : require\n"
                                    "precision highp float;\n"
                                    "#define SourceSampler highp samplerExternalOES\n";
        if (!build(externalProgram_, VertexShader, QByteArray(External) + FragmentShader))
            return false;
    }

    constexpr char OverlayVertex[]   = R"glsl(
uniform vec4 bounds;
out vec2 uv;
void main()
{
    vec2 corner = vec2((gl_VertexID & 1) != 0 ? 1.0 : 0.0,
                       (gl_VertexID & 2) != 0 ? 1.0 : 0.0);
    gl_Position = vec4(mix(bounds.x, bounds.z, corner.x),
                       mix(bounds.y, bounds.w, corner.y), 0.0, 1.0);
    uv = vec2(corner.x, 1.0 - corner.y);
}
)glsl";
    constexpr char OverlayFragment[] = R"glsl(
in vec2 uv;
uniform sampler2D overlayTexture;
out vec4 fragmentColor;
void main()
{
    fragmentColor = texture(overlayTexture, uv);
}
)glsl";
    if (!build(overlayProgram_, OverlayVertex, version + OverlayFragment)) return false;

    if (!vertexArrayObject_.create()) {
        *error = QStringLiteral("Could not create the fullscreen triangle VAO.");
        release();
        return false;
    }

    ready_ = true;
    return true;
}

bool FullscreenTextureRenderer::isReady() const noexcept {
    return ready_;
}

bool FullscreenTextureRenderer::render(unsigned int texture, bool y0Top, GLenum target) {
    auto &program = target == GL_TEXTURE_2D ? program_ : externalProgram_;
    if (!ready_ || gl_ == nullptr || program == nullptr) {
        return false;
    }

    gl_->glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
    gl_->glClear(GL_COLOR_BUFFER_BIT);
    if (texture == 0) {
        return false;
    }

    if (!program->bind()) {
        return false;
    }
    vertexArrayObject_.bind();
    program->setUniformValue("sourceTexture", 0);
    program->setUniformValue("y0Top", y0Top ? 1 : 0);

    gl_->glActiveTexture(GL_TEXTURE0);
    gl_->glBindTexture(target, texture);
    gl_->glDrawArrays(GL_TRIANGLES, 0, 3);
    gl_->glBindTexture(target, 0);

    program->release();
    vertexArrayObject_.release();
    return true;
}

bool FullscreenTextureRenderer::renderOverlay(unsigned int texture, float leftNdc, float bottomNdc,
                                              float rightNdc, float topNdc) {
    if (!ready_ || gl_ == nullptr || overlayProgram_ == nullptr || texture == 0) {
        return false;
    }
    if (!overlayProgram_->bind()) {
        return false;
    }

    const GLboolean blendWasEnabled = gl_->glIsEnabled(GL_BLEND);
    gl_->glEnable(GL_BLEND);
    gl_->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    vertexArrayObject_.bind();
    overlayProgram_->setUniformValue("overlayTexture", 0);
    overlayProgram_->setUniformValue("bounds", leftNdc, bottomNdc, rightNdc, topNdc);

    gl_->glActiveTexture(GL_TEXTURE0);
    gl_->glBindTexture(GL_TEXTURE_2D, texture);
    gl_->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl_->glBindTexture(GL_TEXTURE_2D, 0);

    overlayProgram_->release();
    vertexArrayObject_.release();
    if (!blendWasEnabled) {
        gl_->glDisable(GL_BLEND);
    }
    return true;
}

void FullscreenTextureRenderer::release() noexcept {
    if (ready_) {
        vertexArrayObject_.destroy();
    }
    externalProgram_.reset();
    overlayProgram_.reset();
    program_.reset();
    gl_    = nullptr;
    ready_ = false;
}

} // namespace vqt
