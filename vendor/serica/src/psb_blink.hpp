// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"
#include <array>
#include <map>
#include <string_view>
#include <vector>

namespace serica::psb {

// The autonomous blink envelope is independent of the authored eye channel.
// The caller supplies that base value after evaluating normal expressions.
class BlinkControls {
public:
    BlinkControls() = default;
    explicit BlinkControls(const PsbValue& metadata);
    bool enabled() const noexcept;
    void set_enabled(bool value);
    void share_random_state(const BlinkControls& source) noexcept { random_ = source.random_; }
    void advance(float frames);
    float value(std::string_view name, float authored) const noexcept;
    PsbValue state() const;
    void restore(const PsbValue&);
    void apply(std::map<std::string, float, std::less<>>& variables) const;

private:
    enum class Phase { interval, closing, hold, opening };
    struct Eye {
        std::string label;
        float begin, end, minimum, maximum, duration;
        float position = 0, timer = 0;
        bool active = false;
        Phase phase = Phase::interval;
        void next_interval(std::array<std::uint32_t, 4>& random);
        void advance(float dt, std::array<std::uint32_t, 4>& random);
        float sample(float authored) const noexcept;
    };
    std::vector<Eye> eyes_;
    std::array<std::uint32_t, 4> random_{123456789u, 362436069u, 521288629u, 0};
};

} // namespace serica::psb

