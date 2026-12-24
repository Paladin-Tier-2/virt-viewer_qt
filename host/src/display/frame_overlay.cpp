#include "display/frame_overlay.hpp"

#include <QPainter>

namespace vqt {

namespace {
constexpr int UpdateMs = 125;
constexpr int BarWidth = 2;
constexpr int Margin = 10;
constexpr int GraphHeight = 32;
constexpr int GraphWidth = FrameHistory::Capacity * BarWidth;
} // namespace

FrameOverlay::FrameOverlay(QWidget &parent) : QWidget(&parent) {
    setObjectName(QStringLiteral("frameOverlay"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(GraphWidth + 2 * Margin, 84);
    move(Margin, Margin);
    auto label = font();
    label.setPixelSize(13);
    setFont(label);

    // Updating a child widget can cause another Qt composition. Coalesce
    // samples and stop entirely when the guest stops supplying frames.
    repaintTimer_.setSingleShot(true);
    repaintTimer_.setInterval(UpdateMs);
    connect(&repaintTimer_, &QTimer::timeout, this, [this] {
        log_.flush();
        update();
    });
}

void FrameOverlay::record(Presentation sample) {
    log_.append(sample);
    if (!sample.discarded && sample.time) history_.record(sample.time, sample.refresh);
    if (!repaintTimer_.isActive()) repaintTimer_.start();
}

void FrameOverlay::reset() {
    repaintTimer_.stop();
    log_.flush();
    history_.clear();
    update();
}

void FrameOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(12, 17, 24, 225));
    painter.setPen(Qt::white);
    if (!history_.size()) {
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("Waiting for presentation"));
        return;
    }
    const auto stats = history_.stats();
    painter.drawText(Margin, 17, QStringLiteral("%1 FPS").arg(stats.fps, 0, 'f', 0));
    painter.drawText(Margin, 35, QStringLiteral("%1 ms avg    %2 ms max")
                                    .arg(stats.meanMs, 0, 'f', 2)
                                    .arg(stats.worstMs, 0, 'f', 2));
    drawGraph(painter);
}

void FrameOverlay::drawGraph(QPainter &painter) const {
    const auto period = history_.periodUs();
    // Scale to three refresh periods, or 50 ms for unknown output timing.
    const auto scale = period > 0 ? 3 * period : 50000;
    const int bottom = height() - Margin;
    int x = Margin + GraphWidth - history_.size() * BarWidth;
    for (int i = 0; i < history_.size(); ++i, x += BarWidth) {
        const auto dt = history_.intervalUs(i);
        const int h = std::clamp<int>(dt * GraphHeight / scale, 1, GraphHeight);
        const bool late = period > 0 && dt > period + period / 2;
        painter.fillRect(x, bottom - h, BarWidth, h,
                         late ? QColor(255, 166, 74) : QColor(65, 213, 184));
    }
}

} // namespace vqt
