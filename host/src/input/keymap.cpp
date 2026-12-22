#include "input/keymap.hpp"

#include <linux/input-event-codes.h>

#include <array>

namespace vqt {
namespace {

struct KeyMapping {
    std::uint32_t evdevCode;
    QNumber qnumber;
};

constexpr std::array mappings{
    KeyMapping{KEY_ESC, QNumber::Escape},
    KeyMapping{KEY_1, QNumber::Digit1},
    KeyMapping{KEY_2, QNumber::Digit2},
    KeyMapping{KEY_3, QNumber::Digit3},
    KeyMapping{KEY_4, QNumber::Digit4},
    KeyMapping{KEY_5, QNumber::Digit5},
    KeyMapping{KEY_6, QNumber::Digit6},
    KeyMapping{KEY_7, QNumber::Digit7},
    KeyMapping{KEY_8, QNumber::Digit8},
    KeyMapping{KEY_9, QNumber::Digit9},
    KeyMapping{KEY_0, QNumber::Digit0},
    KeyMapping{KEY_MINUS, QNumber::Minus},
    KeyMapping{KEY_EQUAL, QNumber::Equal},
    KeyMapping{KEY_BACKSPACE, QNumber::Backspace},
    KeyMapping{KEY_TAB, QNumber::Tab},
    KeyMapping{KEY_Q, QNumber::Q},
    KeyMapping{KEY_W, QNumber::W},
    KeyMapping{KEY_E, QNumber::E},
    KeyMapping{KEY_R, QNumber::R},
    KeyMapping{KEY_T, QNumber::T},
    KeyMapping{KEY_Y, QNumber::Y},
    KeyMapping{KEY_U, QNumber::U},
    KeyMapping{KEY_I, QNumber::I},
    KeyMapping{KEY_O, QNumber::O},
    KeyMapping{KEY_P, QNumber::P},
    KeyMapping{KEY_LEFTBRACE, QNumber::BracketLeft},
    KeyMapping{KEY_RIGHTBRACE, QNumber::BracketRight},
    KeyMapping{KEY_ENTER, QNumber::Enter},
    KeyMapping{KEY_LEFTCTRL, QNumber::CtrlLeft},
    KeyMapping{KEY_A, QNumber::A},
    KeyMapping{KEY_S, QNumber::S},
    KeyMapping{KEY_D, QNumber::D},
    KeyMapping{KEY_F, QNumber::F},
    KeyMapping{KEY_G, QNumber::G},
    KeyMapping{KEY_H, QNumber::H},
    KeyMapping{KEY_J, QNumber::J},
    KeyMapping{KEY_K, QNumber::K},
    KeyMapping{KEY_L, QNumber::L},
    KeyMapping{KEY_SEMICOLON, QNumber::Semicolon},
    KeyMapping{KEY_APOSTROPHE, QNumber::Apostrophe},
    KeyMapping{KEY_GRAVE, QNumber::GraveAccent},
    KeyMapping{KEY_LEFTSHIFT, QNumber::ShiftLeft},
    KeyMapping{KEY_BACKSLASH, QNumber::Backslash},
    KeyMapping{KEY_Z, QNumber::Z},
    KeyMapping{KEY_X, QNumber::X},
    KeyMapping{KEY_C, QNumber::C},
    KeyMapping{KEY_V, QNumber::V},
    KeyMapping{KEY_B, QNumber::B},
    KeyMapping{KEY_N, QNumber::N},
    KeyMapping{KEY_M, QNumber::M},
    KeyMapping{KEY_COMMA, QNumber::Comma},
    KeyMapping{KEY_DOT, QNumber::Dot},
    KeyMapping{KEY_SLASH, QNumber::Slash},
    KeyMapping{KEY_RIGHTSHIFT, QNumber::ShiftRight},
    KeyMapping{KEY_KPASTERISK, QNumber::KeypadAsterisk},
    KeyMapping{KEY_LEFTALT, QNumber::AltLeft},
    KeyMapping{KEY_SPACE, QNumber::Space},
    KeyMapping{KEY_CAPSLOCK, QNumber::CapsLock},
    KeyMapping{KEY_F1, QNumber::F1},
    KeyMapping{KEY_F2, QNumber::F2},
    KeyMapping{KEY_F3, QNumber::F3},
    KeyMapping{KEY_F4, QNumber::F4},
    KeyMapping{KEY_F5, QNumber::F5},
    KeyMapping{KEY_F6, QNumber::F6},
    KeyMapping{KEY_F7, QNumber::F7},
    KeyMapping{KEY_F8, QNumber::F8},
    KeyMapping{KEY_F9, QNumber::F9},
    KeyMapping{KEY_F10, QNumber::F10},
    KeyMapping{KEY_NUMLOCK, QNumber::NumLock},
    KeyMapping{KEY_SCROLLLOCK, QNumber::ScrollLock},
    KeyMapping{KEY_KP7, QNumber::Keypad7},
    KeyMapping{KEY_KP8, QNumber::Keypad8},
    KeyMapping{KEY_KP9, QNumber::Keypad9},
    KeyMapping{KEY_KPMINUS, QNumber::KeypadSubtract},
    KeyMapping{KEY_KP4, QNumber::Keypad4},
    KeyMapping{KEY_KP5, QNumber::Keypad5},
    KeyMapping{KEY_KP6, QNumber::Keypad6},
    KeyMapping{KEY_KPPLUS, QNumber::KeypadAdd},
    KeyMapping{KEY_KP1, QNumber::Keypad1},
    KeyMapping{KEY_KP2, QNumber::Keypad2},
    KeyMapping{KEY_KP3, QNumber::Keypad3},
    KeyMapping{KEY_KP0, QNumber::Keypad0},
    KeyMapping{KEY_KPDOT, QNumber::KeypadDecimal},
    KeyMapping{KEY_102ND, QNumber::Less},
    KeyMapping{KEY_F11, QNumber::F11},
    KeyMapping{KEY_F12, QNumber::F12},
    KeyMapping{KEY_SYSRQ, QNumber::PrintScreen},
    KeyMapping{KEY_HOME, QNumber::Home},
    KeyMapping{KEY_PAGEUP, QNumber::PageUp},
    KeyMapping{KEY_PAGEDOWN, QNumber::PageDown},
    KeyMapping{KEY_END, QNumber::End},
    KeyMapping{KEY_LEFT, QNumber::Left},
    KeyMapping{KEY_UP, QNumber::Up},
    KeyMapping{KEY_DOWN, QNumber::Down},
    KeyMapping{KEY_RIGHT, QNumber::Right},
    KeyMapping{KEY_RIGHTCTRL, QNumber::CtrlRight},
    KeyMapping{KEY_KPENTER, QNumber::KeypadEnter},
    KeyMapping{KEY_KPSLASH, QNumber::KeypadDivide},
    KeyMapping{KEY_RIGHTALT, QNumber::AltRight},
    KeyMapping{KEY_INSERT, QNumber::Insert},
    KeyMapping{KEY_DELETE, QNumber::Delete},
    KeyMapping{KEY_LEFTMETA, QNumber::MetaLeft},
    KeyMapping{KEY_RIGHTMETA, QNumber::MetaRight},
    KeyMapping{KEY_MENU, QNumber::Menu},
};

} // namespace

std::optional<QNumber> qnumberFromEvdev(std::uint32_t evdevCode) noexcept {
    for (const auto &mapping : mappings) {
        if (mapping.evdevCode == evdevCode) {
            return mapping.qnumber;
        }
    }
    return std::nullopt;
}

std::optional<QNumber> PressedKeySet::press(std::uint32_t evdevCode) {
    const auto qnumber = qnumberFromEvdev(evdevCode);
    if (qnumber) {
        pressed_.try_emplace(evdevCode, *qnumber);
    }
    return qnumber;
}

std::optional<QNumber> PressedKeySet::release(std::uint32_t evdevCode) {
    const auto pressed = pressed_.find(evdevCode);
    if (pressed == pressed_.end()) {
        return std::nullopt;
    }

    const QNumber qnumber = pressed->second;
    pressed_.erase(pressed);
    return qnumber;
}

std::vector<QNumber> PressedKeySet::releaseAll() {
    std::vector<QNumber> released;
    released.reserve(pressed_.size());
    for (const auto &[evdevCode, qnumber] : pressed_) {
        static_cast<void>(evdevCode);
        released.push_back(qnumber);
    }
    pressed_.clear();
    return released;
}

bool PressedKeySet::empty() const noexcept {
    return pressed_.empty();
}

} // namespace vqt
