#pragma once

#include "wire.hpp"

#include <optional>
#include <variant>
#include <vector>

namespace vqt {

class GestureMachine {
public:
    std::vector<wire::TouchGesture> onTouchpadScroll(
        float dxPx,
        float dyPx,
        bool isEnd,
        float anchorX = 0.0F,
        float anchorY = 0.0F);
    std::vector<wire::TouchGesture> onPinch(
        wire::GesturePhase phase,
        float dxPx,
        float dyPx,
        float scale,
        float anchorX = 0.0F,
        float anchorY = 0.0F);
    std::vector<wire::TouchGesture> onFocusLost();
    std::optional<wire::TouchGesture> heartbeat() const;

    bool active() const noexcept;

private:
    struct Idle {};
    struct Panning {};
    struct Pinching {
        float scale;
    };

    std::variant<Idle, Panning, Pinching> state_ = Idle{};
};

}
