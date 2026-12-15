#pragma once

#include "wire.hpp"

#include <variant>
#include <vector>

namespace vqt {

class GestureMachine {
public:
    std::vector<wire::TouchGesture> onTouchpadScroll(float dxPx, float dyPx, bool isEnd);
    std::vector<wire::TouchGesture> onPinch(
        wire::GesturePhase phase,
        float dxPx,
        float dyPx,
        float scale);
    std::vector<wire::TouchGesture> onFocusLost();

    bool active() const noexcept;

private:
    struct Idle {};
    struct Panning {};
    struct Pinching {};

    std::variant<Idle, Panning, Pinching> state_ = Idle{};
};

}
