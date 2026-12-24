#pragma once

#include "display/presentation_feedback.hpp"

#include <QThreadPool>
#include <QTimer>
#include <vector>

namespace vqt {

// Only the GUI thread touches pending_. A single worker writes batches in
// order so filesystem stalls don't become part of the measured frame times.
class FrameLog {
  public:
    FrameLog();
    ~FrameLog();
    void append(Presentation sample);

  private:
    void flush(bool stop = false);
    QTimer timer_;
    QString path_;
    std::vector<Presentation> pending_;
    QThreadPool writer_;
};

} // namespace vqt
