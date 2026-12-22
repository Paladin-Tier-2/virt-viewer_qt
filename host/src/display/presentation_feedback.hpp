#pragma once

#include <cstdint>
#include <functional>
#include <memory>

class QWindow;

namespace vqt {

struct Presentation {
    std::uint64_t frame;
    // Microseconds in CLOCK_MONOTONIC, or zero for an incompatible clock.
    std::int64_t time;
    std::int64_t refresh;
    bool discarded;
    bool vsync;
};

class PresentationFeedback {
  public:
    using Handler = std::function<void(Presentation)>;
    PresentationFeedback(Handler handler, std::function<void()> ready);
    ~PresentationFeedback();
    bool request(QWindow *window, std::uint64_t frame);

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vqt
