// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"
#include <deque>
#include <memory>
#include <utility>

namespace serica::psb {
// Eyes and eyebrows use the same directed search over their authored scalar
// intervals. A junction connects distinct frame numbers without interpolation.
class GraphControl {
public:
    explicit GraphControl(const PsbValue& definition);
    float initial() const noexcept;
    bool running() const noexcept { return !pending_.empty() || !segments_.empty(); }
    void command(float& value, float target, float duration, float exponent, bool append);
    void process(float& value, float frames);
    void skip(float& value);
    void assign_playback(const GraphControl& source);
    PsbValue state() const;
    void restore(const PsbValue& state);
private:
    using Segment = std::pair<float,float>;
    struct Layout;
    struct Command { float target, duration, exponent; };
    std::shared_ptr<const Layout> layout_;
    std::deque<Command> pending_;
    std::deque<Segment> segments_;
    float total_ = 0, travelled_ = 0, rate_ = 0, exponent_ = 1;
    bool on_segment_ = false;
};
}
