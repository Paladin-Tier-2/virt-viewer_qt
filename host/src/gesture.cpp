#include "gesture.hpp"

#include <cmath>
#include <type_traits>

namespace vqt {
namespace {

wire::TouchGesture event(wire::GesturePhase phase, float dxPx = 0.0F, float dyPx = 0.0F,
                         float scale = 1.0F)
{
    return {phase, dxPx, dyPx, scale};
}

bool finiteInput(float dxPx, float dyPx, float scale, float anchorX, float anchorY)
{
    return std::isfinite(dxPx) && std::isfinite(dyPx) && std::isfinite(scale)
        && std::isfinite(anchorX) && std::isfinite(anchorY) && scale > 0.0F;
}

}

std::vector<wire::TouchGesture> GestureMachine::onTouchpadScroll(
    float dxPx, float dyPx, bool isEnd, float anchorX, float anchorY)
{
    if (!finiteInput(dxPx, dyPx, 1.0F, anchorX, anchorY)) {
        return onFocusLost();
    }

    std::vector<wire::TouchGesture> events;
    if (std::holds_alternative<Idle>(state_)) {
        if (isEnd) {
            return events;
        }
        state_ = Panning{};
        events.push_back(event(wire::GesturePhase::Begin, anchorX, anchorY));
        if (dxPx != 0.0F || dyPx != 0.0F) {
            events.push_back(event(wire::GesturePhase::Update, dxPx, dyPx));
        }
        return events;
    }

    if (!std::holds_alternative<Panning>(state_)) {
        return events;
    }

    if (isEnd) {
        if (dxPx != 0.0F || dyPx != 0.0F) {
            events.push_back(event(wire::GesturePhase::Update, dxPx, dyPx));
        }
        events.push_back(event(wire::GesturePhase::End, dxPx, dyPx));
        state_ = Idle{};
    } else if (dxPx != 0.0F || dyPx != 0.0F) {
        events.push_back(event(wire::GesturePhase::Update, dxPx, dyPx));
    }
    return events;
}

std::vector<wire::TouchGesture> GestureMachine::onPinch(
    wire::GesturePhase phase, float dxPx, float dyPx, float scale,
    float anchorX, float anchorY)
{
    if (!finiteInput(dxPx, dyPx, scale, anchorX, anchorY)) {
        return onFocusLost();
    }

    std::vector<wire::TouchGesture> events;
    const bool isIdle = std::holds_alternative<Idle>(state_);
    const bool isPanning = std::holds_alternative<Panning>(state_);
    const bool isPinching = std::holds_alternative<Pinching>(state_);

    if (phase == wire::GesturePhase::Begin) {
        if (isPinching) {
            return events;
        }
        if (isPanning) {
            events.push_back(event(wire::GesturePhase::End));
        }
        state_ = Pinching{1.0F};
        events.push_back(event(wire::GesturePhase::Begin, anchorX, anchorY));
        return events;
    }

    if (phase == wire::GesturePhase::Update) {
        if (isIdle || isPanning) {
            if (isPanning) {
                events.push_back(event(wire::GesturePhase::End));
            }
            state_ = Pinching{1.0F};
            events.push_back(event(wire::GesturePhase::Begin, anchorX, anchorY));
        }
        if (std::holds_alternative<Pinching>(state_)) {
            std::get<Pinching>(state_).scale = scale;
            events.push_back(event(wire::GesturePhase::Update, dxPx, dyPx, scale));
        }
        return events;
    }

    if (isIdle) {
        return events;
    }

    events.push_back(event(phase, dxPx, dyPx, scale));
    state_ = Idle{};
    return events;
}

std::vector<wire::TouchGesture> GestureMachine::onFocusLost()
{
    if (!active()) {
        return {};
    }
    state_ = Idle{};
    return {event(wire::GesturePhase::Cancel)};
}

std::optional<wire::TouchGesture> GestureMachine::heartbeat() const
{
    if (std::holds_alternative<Panning>(state_)) {
        return event(wire::GesturePhase::Update);
    }
    if (const auto *pinching = std::get_if<Pinching>(&state_)) {
        return event(wire::GesturePhase::Update, 0.0F, 0.0F, pinching->scale);
    }
    return std::nullopt;
}

bool GestureMachine::active() const noexcept
{
    return !std::holds_alternative<Idle>(state_);
}

}
