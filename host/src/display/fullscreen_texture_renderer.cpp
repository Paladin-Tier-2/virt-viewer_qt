#include "display/fullscreen_texture_renderer.hpp"

#include <QOpenGLShader>

namespace vqt {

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

    program_                        = std::make_unique<QOpenGLShaderProgram>();
    constexpr char VertexShader[]   = R"glsl(#version 330 core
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
        !program_->addShaderFromSourceCode(QOpenGLShader::Fragment, FragmentShader) ||
        !program_->link()) {
        *error = program_->log();
        program_.reset();
        gl_ = nullptr;
        return false;
    }

    overlayProgram_                     = std::make_unique<QOpenGLShaderProgram>();
    constexpr char OverlayVertex[]      = R"glsl(#version 330 core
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
    constexpr char OverlayFragment[]    = R"glsl(#version 330 core
in vec2 uv;
uniform sampler2D overlayTexture;
out vec4 fragmentColor;
void main()
{
    fragmentColor = texture(overlayTexture, uv);
}
)glsl";
    if (!overlayProgram_->addShaderFromSourceCode(QOpenGLShader::Vertex, OverlayVertex) ||
        !overlayProgram_->addShaderFromSourceCode(QOpenGLShader::Fragment, OverlayFragment) ||
        !overlayProgram_->link()) {
        *error = overlayProgram_->log();
        overlayProgram_.reset();
        program_.reset();
        gl_ = nullptr;
        return false;
    }

    if (!vertexArrayObject_.create()) {
        *error = QStringLiteral("Could not create the fullscreen triangle VAO.");
        overlayProgram_.reset();
        program_.reset();
        gl_ = nullptr;
        return false;
    }

    ready_ = true;
    return true;
}

bool FullscreenTextureRenderer::isReady() const noexcept {
    return ready_;
}

bool FullscreenTextureRenderer::render(unsigned int texture, bool y0Top) {
    if (!ready_ || gl_ == nullptr || program_ == nullptr) {
        return false;
    }

    gl_->glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
    gl_->glClear(GL_COLOR_BUFFER_BIT);
    if (texture == 0) {
        return false;
    }

    if (!program_->bind()) {
        return false;
    }
    vertexArrayObject_.bind();
    program_->setUniformValue("sourceTexture", 0);
    program_->setUniformValue("y0Top", y0Top ? 1 : 0);

    gl_->glActiveTexture(GL_TEXTURE0);
    gl_->glBindTexture(GL_TEXTURE_2D, texture);
    gl_->glDrawArrays(GL_TRIANGLES, 0, 3);
    gl_->glBindTexture(GL_TEXTURE_2D, 0);

    program_->release();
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
    overlayProgram_.reset();
    program_.reset();
    gl_    = nullptr;
    ready_ = false;
}

} // namespace vqt
