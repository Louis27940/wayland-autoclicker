#pragma once

#include <cstdint>

class InputInjector {
public:
    InputInjector() = default;
    virtual ~InputInjector() = default;

    InputInjector(const InputInjector&) = delete;
    InputInjector& operator=(const InputInjector&) = delete;
    InputInjector(InputInjector&&) = delete;
    InputInjector& operator=(InputInjector&&) = delete;

    // button: Linux input-event-codes (e.g. BTN_LEFT, BTN_RIGHT, BTN_MIDDLE)
    // pressed: true = press (down), false = release (up)
    // Returns true if the message was accepted for delivery locally
    [[nodiscard]] virtual bool sendButton(uint32_t button, bool pressed) = 0;

    // dx, dy: relative motion in pixels
    // Returns true if the message was accepted for delivery locally
    [[nodiscard]] virtual bool sendMotion(double dx, double dy) = 0;
};
