#pragma once

#include "display/frame_history.hpp"

#include <QTimer>
#include <QWidget>

namespace vqt {

class FrameOverlay final : public QWidget {
  public:
    explicit FrameOverlay(QWidget &parent);
    void record(std::int64_t timeUs, std::int64_t periodUs);
    void reset();

  private:
    void paintEvent(QPaintEvent *) override;
    void drawGraph(QPainter &painter) const;

    FrameHistory history_;
    QTimer repaintTimer_;
};

} // namespace vqt
