#pragma once

#include "display/frame_history.hpp"
#include "display/frame_log.hpp"

#include <QTimer>
#include <QWidget>

namespace vqt {

class FrameOverlay final : public QWidget {
  public:
    explicit FrameOverlay(QWidget &parent);
    void record(Presentation sample);
    void reset();

  private:
    void paintEvent(QPaintEvent *) override;
    void drawGraph(QPainter &painter) const;

    FrameHistory history_;
    FrameLog log_;
    QTimer repaintTimer_;
};

} // namespace vqt
