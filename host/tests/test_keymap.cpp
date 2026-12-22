#include "input/keymap.hpp"

#include "test_support.hpp"

#include <linux/input-event-codes.h>

#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

using vqt::PressedKeySet;
using vqt::QNumber;

void expect(std::uint32_t evdev, QNumber qnumber) {
    CHECK(vqt::qnumberFromEvdev(evdev) == qnumber);
}

void testAsciiKeys() {
    expect(KEY_A, QNumber::A);
    expect(KEY_B, QNumber::B);
    expect(KEY_C, QNumber::C);
    expect(KEY_D, QNumber::D);
    expect(KEY_E, QNumber::E);
    expect(KEY_F, QNumber::F);
    expect(KEY_G, QNumber::G);
    expect(KEY_H, QNumber::H);
    expect(KEY_I, QNumber::I);
    expect(KEY_J, QNumber::J);
    expect(KEY_K, QNumber::K);
    expect(KEY_L, QNumber::L);
    expect(KEY_M, QNumber::M);
    expect(KEY_N, QNumber::N);
    expect(KEY_O, QNumber::O);
    expect(KEY_P, QNumber::P);
    expect(KEY_Q, QNumber::Q);
    expect(KEY_R, QNumber::R);
    expect(KEY_S, QNumber::S);
    expect(KEY_T, QNumber::T);
    expect(KEY_U, QNumber::U);
    expect(KEY_V, QNumber::V);
    expect(KEY_W, QNumber::W);
    expect(KEY_X, QNumber::X);
    expect(KEY_Y, QNumber::Y);
    expect(KEY_Z, QNumber::Z);
    expect(KEY_1, QNumber::Digit1);
    expect(KEY_2, QNumber::Digit2);
    expect(KEY_3, QNumber::Digit3);
    expect(KEY_4, QNumber::Digit4);
    expect(KEY_5, QNumber::Digit5);
    expect(KEY_6, QNumber::Digit6);
    expect(KEY_7, QNumber::Digit7);
    expect(KEY_8, QNumber::Digit8);
    expect(KEY_9, QNumber::Digit9);
    expect(KEY_0, QNumber::Digit0);
    CHECK(static_cast<std::uint32_t>(QNumber::Escape) == 0x01);
    CHECK(static_cast<std::uint32_t>(QNumber::A) == 0x1e);
}

void testPunctuationAndEditingKeys() {
    expect(KEY_MINUS, QNumber::Minus);
    expect(KEY_EQUAL, QNumber::Equal);
    expect(KEY_LEFTBRACE, QNumber::BracketLeft);
    expect(KEY_RIGHTBRACE, QNumber::BracketRight);
    expect(KEY_BACKSLASH, QNumber::Backslash);
    expect(KEY_SEMICOLON, QNumber::Semicolon);
    expect(KEY_APOSTROPHE, QNumber::Apostrophe);
    expect(KEY_GRAVE, QNumber::GraveAccent);
    expect(KEY_COMMA, QNumber::Comma);
    expect(KEY_DOT, QNumber::Dot);
    expect(KEY_SLASH, QNumber::Slash);
    expect(KEY_102ND, QNumber::Less);
    expect(KEY_SPACE, QNumber::Space);
    expect(KEY_ENTER, QNumber::Enter);
    expect(KEY_ESC, QNumber::Escape);
    expect(KEY_TAB, QNumber::Tab);
    expect(KEY_BACKSPACE, QNumber::Backspace);
    expect(KEY_DELETE, QNumber::Delete);
    expect(KEY_SYSRQ, QNumber::PrintScreen);
}

void testModifiersNavigationAndFunctionKeys() {
    expect(KEY_LEFTSHIFT, QNumber::ShiftLeft);
    expect(KEY_RIGHTSHIFT, QNumber::ShiftRight);
    expect(KEY_LEFTCTRL, QNumber::CtrlLeft);
    expect(KEY_RIGHTCTRL, QNumber::CtrlRight);
    expect(KEY_LEFTALT, QNumber::AltLeft);
    expect(KEY_RIGHTALT, QNumber::AltRight);
    expect(KEY_LEFTMETA, QNumber::MetaLeft);
    expect(KEY_RIGHTMETA, QNumber::MetaRight);
    expect(KEY_MENU, QNumber::Menu);
    expect(KEY_LEFT, QNumber::Left);
    expect(KEY_UP, QNumber::Up);
    expect(KEY_DOWN, QNumber::Down);
    expect(KEY_RIGHT, QNumber::Right);
    expect(KEY_HOME, QNumber::Home);
    expect(KEY_END, QNumber::End);
    expect(KEY_PAGEUP, QNumber::PageUp);
    expect(KEY_PAGEDOWN, QNumber::PageDown);
    expect(KEY_INSERT, QNumber::Insert);
    expect(KEY_F1, QNumber::F1);
    expect(KEY_F2, QNumber::F2);
    expect(KEY_F3, QNumber::F3);
    expect(KEY_F4, QNumber::F4);
    expect(KEY_F5, QNumber::F5);
    expect(KEY_F6, QNumber::F6);
    expect(KEY_F7, QNumber::F7);
    expect(KEY_F8, QNumber::F8);
    expect(KEY_F9, QNumber::F9);
    expect(KEY_F10, QNumber::F10);
    expect(KEY_F11, QNumber::F11);
    expect(KEY_F12, QNumber::F12);
    CHECK(static_cast<std::uint32_t>(QNumber::Up) == 0xc8);
    CHECK(static_cast<std::uint32_t>(QNumber::Delete) == 0xd3);
    CHECK(static_cast<std::uint32_t>(QNumber::MetaLeft) == 0xdb);
    CHECK(!vqt::qnumberFromEvdev(KEY_RESERVED));
}

void testPressedKeyAutoRepeatAndRelease() {
    PressedKeySet pressed;
    CHECK(pressed.press(KEY_BACKSPACE) == QNumber::Backspace);
    CHECK(pressed.press(KEY_BACKSPACE) == QNumber::Backspace);
    CHECK(pressed.release(KEY_BACKSPACE) == QNumber::Backspace);
    CHECK(!pressed.release(KEY_BACKSPACE));
    CHECK(pressed.empty());
}

void testFocusOutReleasesEachHeldKeyOnce() {
    PressedKeySet pressed;
    CHECK(pressed.press(KEY_LEFTCTRL) == QNumber::CtrlLeft);
    CHECK(pressed.press(KEY_B) == QNumber::B);
    CHECK(pressed.press(KEY_F11) == QNumber::F11);
    CHECK(pressed.press(KEY_B) == QNumber::B);

    const std::vector<QNumber> expected{QNumber::CtrlLeft, QNumber::B, QNumber::F11};
    CHECK(pressed.releaseAll() == expected);
    CHECK(pressed.empty());
    CHECK(pressed.releaseAll().empty());
}

void run() {
    testAsciiKeys();
    testPunctuationAndEditingKeys();
    testModifiersNavigationAndFunctionKeys();
    testPressedKeyAutoRepeatAndRelease();
    testFocusOutReleasesEachHeldKeyOnce();
}

} // namespace

int main() {
    try {
        run();
        return EXIT_SUCCESS;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
