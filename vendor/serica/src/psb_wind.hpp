// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"
#include <array>
#include <cstdint>
#include <deque>

namespace serica::psb {
// The SDK's rotation receiver stores radians modulo one turn and selects the
// shortest path when a positive-duration command begins.
class Rotation {
public:
    void set(float radians, float duration, float easing, bool append = false);
    void advance(float frames);
    void skip() noexcept;
    float get() const noexcept { return current_; }
    PsbValue state() const;
    void restore(const PsbValue&);
    bool animating() const noexcept { return !commands_.empty() || running_; }
private:
    struct Command { float target, rate, exponent; };
    std::deque<Command> commands_;
    float current_ = 0, begin_ = 0, end_ = 0;
    float exponent_ = 1, progress_ = 0, rate_ = 0;
    bool running_ = false;
};

// The native instance shares this xorshift stream. An explicit fourth seed
// permits repeatable tests without relying on the real process clock.
class WindRandom {
public:
    explicit WindRandom(std::uint32_t seed);
    float next() noexcept;
private:
    std::array<std::uint32_t, 4> words_;
};
class Wind {
public:
    void start(float start, float goal, float speed, float low, float high, float model_scale);
    void assign_configuration(const Wind& source, float model_scale);
    void stop() noexcept;
    void advance(float frames);
    void advance(float frames, WindRandom& random);
    float at(float position) const noexcept;
    PsbValue state() const;
    void restore(const PsbValue&, float model_scale = 1.f);
    bool active() const noexcept { return active_; }
private:
    struct Pulse { float center = 0, power = 0; bool live = false; };
    std::array<Pulse, 128> pulses_{};
    float input_start_ = 0, input_goal_ = 0, start_ = 0, goal_ = 0;
    float input_speed_ = 0, speed_ = 0, low_ = 0, high_ = 0, timer_ = 0;
    bool active_ = false;
    void update(float frames, WindRandom& random);
};
} // namespace serica::psb

