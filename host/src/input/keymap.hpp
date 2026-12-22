#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace vqt {

enum class QNumber : std::uint32_t {
    Escape         = 0x01,
    Digit1         = 0x02,
    Digit2         = 0x03,
    Digit3         = 0x04,
    Digit4         = 0x05,
    Digit5         = 0x06,
    Digit6         = 0x07,
    Digit7         = 0x08,
    Digit8         = 0x09,
    Digit9         = 0x0a,
    Digit0         = 0x0b,
    Minus          = 0x0c,
    Equal          = 0x0d,
    Backspace      = 0x0e,
    Tab            = 0x0f,
    Q              = 0x10,
    W              = 0x11,
    E              = 0x12,
    R              = 0x13,
    T              = 0x14,
    Y              = 0x15,
    U              = 0x16,
    I              = 0x17,
    O              = 0x18,
    P              = 0x19,
    BracketLeft    = 0x1a,
    BracketRight   = 0x1b,
    Enter          = 0x1c,
    CtrlLeft       = 0x1d,
    A              = 0x1e,
    S              = 0x1f,
    D              = 0x20,
    F              = 0x21,
    G              = 0x22,
    H              = 0x23,
    J              = 0x24,
    K              = 0x25,
    L              = 0x26,
    Semicolon      = 0x27,
    Apostrophe     = 0x28,
    GraveAccent    = 0x29,
    ShiftLeft      = 0x2a,
    Backslash      = 0x2b,
    Z              = 0x2c,
    X              = 0x2d,
    C              = 0x2e,
    V              = 0x2f,
    B              = 0x30,
    N              = 0x31,
    M              = 0x32,
    Comma          = 0x33,
    Dot            = 0x34,
    Slash          = 0x35,
    ShiftRight     = 0x36,
    KeypadAsterisk = 0x37,
    AltLeft        = 0x38,
    Space          = 0x39,
    CapsLock       = 0x3a,
    F1             = 0x3b,
    F2             = 0x3c,
    F3             = 0x3d,
    F4             = 0x3e,
    F5             = 0x3f,
    F6             = 0x40,
    F7             = 0x41,
    F8             = 0x42,
    F9             = 0x43,
    F10            = 0x44,
    NumLock        = 0x45,
    ScrollLock     = 0x46,
    Keypad7        = 0x47,
    Keypad8        = 0x48,
    Keypad9        = 0x49,
    KeypadSubtract = 0x4a,
    Keypad4        = 0x4b,
    Keypad5        = 0x4c,
    Keypad6        = 0x4d,
    KeypadAdd      = 0x4e,
    Keypad1        = 0x4f,
    Keypad2        = 0x50,
    Keypad3        = 0x51,
    Keypad0        = 0x52,
    KeypadDecimal  = 0x53,
    PrintScreen    = 0x54,
    Less           = 0x56,
    F11            = 0x57,
    F12            = 0x58,
    KeypadEnter    = 0x9c,
    CtrlRight      = 0x9d,
    Menu           = 0x9e,
    KeypadDivide   = 0xb5,
    AltRight       = 0xb8,
    Home           = 0xc7,
    Up             = 0xc8,
    PageUp         = 0xc9,
    Left           = 0xcb,
    Right          = 0xcd,
    End            = 0xcf,
    Down           = 0xd0,
    PageDown       = 0xd1,
    Insert         = 0xd2,
    Delete         = 0xd3,
    MetaLeft       = 0xdb,
    MetaRight      = 0xdc,
};

std::optional<QNumber> qnumberFromEvdev(std::uint32_t evdevCode) noexcept;

class PressedKeySet {
  public:
    std::optional<QNumber> press(std::uint32_t evdevCode);
    std::optional<QNumber> release(std::uint32_t evdevCode);
    std::vector<QNumber> releaseAll();
    bool empty() const noexcept;

  private:
    std::map<std::uint32_t, QNumber> pressed_;
};

} // namespace vqt
