// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/emote_transition.hpp"
#include "emote_easing.hpp"
#include <cfenv>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#ifdef __FAST_MATH__
#error "E-mote finite transition contracts require IEEE operations without fast-math"
#endif

namespace serica {
namespace {
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559
    && std::numeric_limits<float>::digits == 24, "E-mote transitions require binary32");
float from_bits(std::uint32_t bits) noexcept { float value; std::memcpy(&value, &bits, 4); return value; }
std::uint32_t bits(float value) noexcept { std::uint32_t out; std::memcpy(&out, &value, 4); return out; }
void finite(float value) {
    if ((bits(value) & 0x7f800000u) == 0x7f800000u)
        throw std::invalid_argument("non-finite E-mote transition values are unsupported");
}
void environment() {
    if (std::fegetround() != FE_TONEAREST)
        throw std::logic_error("E-mote transitions require nearest binary32 rounding");
    // Reject FTZ/DAZ configurations as well as a different rounding mode. These
    // exact probes establish gradual underflow for the arithmetic used below.
    volatile float normal = from_bits(0x00800000u), half = 0.5f;
    volatile float tiny = normal * half;
    volatile float restored = tiny + tiny;
    if (bits(tiny) != 0x00400000u || bits(restored) != 0x00800000u)
        throw std::logic_error("E-mote transitions require gradual binary32 underflow");
}
float checked(float value) {
    if (!std::isfinite(value)) throw std::domain_error("E-mote finite transition arithmetic overflow is unsupported");
    return value;
}
// Every volatile store is a distinct binary32 rounding boundary. Do not replace
// these helpers with fma or allow multiplication/addition contraction.
float add(float a, float b) { volatile float value = a + b; return checked(value); }
float subtract(float a, float b) { volatile float value = a - b; return checked(value); }
float multiply(float a, float b) { volatile float value = a * b; return checked(value); }
float divide(float a, float b) { volatile float value = a / b; return checked(value); }
class Busy final {
public:
    explicit Busy(bool& value) : value_(value) {
        if (value_) throw std::logic_error("E-mote transition callback reentry is unsupported");
        value_ = true;
    }
    ~Busy() { value_ = false; }
private:
    bool& value_;
};
void values(const std::array<float, 4>& value, std::uint32_t dimension) {
    for (std::uint32_t i = 0; i < dimension; ++i) finite(value[i]);
}
float remaining_duration(float next, float target) {
    const float difference = subtract(next, target);
    const float adjusted = add(difference, -1.0f);
    return adjusted > 0.0f ? adjusted : 0.0f; // Finite FMAX with positive zero.
}
}

float detail::controller_exponent(float easing) {
    finite(easing);
    if (easing == 0.0f) return 1.0f;
    if (easing > 0.0f) return add(easing, 1.0f);
    const float exponent = divide(1.0f, subtract(1.0f, easing));
    // A subnormal can become zero when widened for a snapshot on a host
    // that flushes denormal operands. Admit only portable active exponents.
    if (exponent < std::numeric_limits<float>::min())
        throw std::invalid_argument("E-mote easing is too negative for a portable transition");
    return exponent;
}
EmoteTransitionController::EmoteTransitionController(EmoteTransitionState initial,
        EmoteTransitionPower power, EmoteTransitionLimits limits)
    : state_(initial), power_(std::move(power)), limits_(limits) {
    if (state_.dimension > 4) throw std::invalid_argument("E-mote finite transition dimension must be 0..4");
    if (limits_.maximum_commands > 65536)
        throw std::length_error("E-mote transition command limit exceeds the embedding bound");
    values(state_.current, state_.dimension); values(state_.start, state_.dimension); values(state_.target, state_.dimension);
    finite(state_.progress); finite(state_.inverse_duration); finite(state_.exponent);
}
void EmoteTransitionController::queue_command(EmoteTransitionCommand command) {
    Busy busy(busy_); environment();
    if (commands_.size() >= limits_.maximum_commands)
        throw std::length_error("E-mote transition command capacity exceeded");
    values(command.target, state_.dimension); finite(command.duration); finite(command.exponent);
    if (command.duration == 0.0f)
        throw std::invalid_argument("zero-duration queued E-mote commands require unsupported admission policy");
    (void)divide(1.0f, command.duration);
    commands_.push_back(command);
}
void EmoteTransitionController::set_command(EmoteTransitionCommand command, bool append) {
    set_command_impl(command, append, false);
}
void EmoteTransitionController::set_command_impl(EmoteTransitionCommand command, bool append, bool scalar_equality) {
    Busy busy(busy_); environment();
    values(command.target, state_.dimension); finite(command.duration); finite(command.exponent);
    if (command.duration <= 0.0f) {
        commands_.clear();
        state_.state = 0;
        for (std::uint32_t i = 0; i < state_.dimension; ++i) state_.current[i] = command.target[i];
        return;
    }
    if (!append && state_.state != 0 &&
        (scalar_equality ? command.target[0] == state_.target[0] :
         std::memcmp(command.target.data(), state_.target.data(), state_.dimension * sizeof(float)) == 0)) {
        if (state_.inverse_duration == 0.0f)
            throw std::domain_error("zero-rate E-mote remaining-duration comparison is unsupported");
        const float remaining = divide(subtract(1.0f, state_.progress), state_.inverse_duration);
        if (remaining < command.duration) return;
    }
    // No-op admission above does not calculate an unused reciprocal or require
    // another queue slot. All checks below are Bridge finite/resource policy.
    (void)divide(1.0f, command.duration);
    if (append ? commands_.size() >= limits_.maximum_commands : limits_.maximum_commands == 0)
        throw std::length_error("E-mote transition command capacity exceeded");
    if (!append) {
        commands_.clear();
        state_.state = 0;
    }
    commands_.push_back(command);
}
void EmoteTransitionController::process(float delta, float* output, std::size_t output_count) {
    Busy busy(busy_); environment(); finite(delta);
    if (output_count < state_.dimension || (state_.dimension && !output))
        throw std::invalid_argument("E-mote transition output does not cover its dimension");
    for (;;) {
        if (state_.state == 1) {
            const float step = multiply(state_.inverse_duration, delta);
            const float progress = add(state_.progress, step);
            // The observed store precedes the branch and external powf call.
            state_.progress = progress;
            const float distance = add(progress, -1.0f);
            if (distance >= from_bits(0xb8d1b717u)) {
                state_.progress = 1.0f;
                for (std::uint32_t i = 0; i < state_.dimension; ++i) state_.current[i] = state_.target[i];
                --state_.state;
                continue;
            }
            if (!power_) throw std::logic_error("E-mote transition interpolation requires an explicit powf provider");
            const float weight = power_(progress, state_.exponent);
            environment(); finite(weight);
            auto next = state_.current;
            for (std::uint32_t i = 0; i < state_.dimension; ++i) {
                const float difference = subtract(state_.target[i], state_.start[i]);
                const float scaled = multiply(weight, difference);
                next[i] = add(state_.start[i], scaled);
            }
            // Unsupported arithmetic never publishes non-finite components.
            // Earlier queue/progress changes remain; this is not global rollback.
            state_.current = next;
            break;
        }
        if (state_.state != 0 || commands_.empty()) break;
        const auto command = commands_.front();
        commands_.pop_front();
        for (std::uint32_t i = 0; i < state_.dimension; ++i) {
            state_.start[i] = state_.current[i];
            state_.target[i] = command.target[i];
        }
        state_.inverse_duration = divide(1.0f, command.duration);
        state_.progress = 0.0f;
        ++state_.state;
        state_.exponent = command.exponent;
        // Reuse the same complete delta for the new command. There is no
        // residual-delta subtraction in the evidenced consumer.
    }
    for (std::uint32_t i = 0; i < state_.dimension; ++i) output[i] = state_.current[i];
}
void EmoteTransitionController::skip() {
    Busy busy(busy_);
    if (!commands_.empty()) {
        state_.state = 0;
        for (std::uint32_t i = 0; i < state_.dimension; ++i) state_.current[i] = commands_.back().target[i];
        commands_.clear(); // Project container policy, not native deque block retention.
    } else if (state_.state != 0) {
        state_.state = 0;
        for (std::uint32_t i = 0; i < state_.dimension; ++i) state_.current[i] = state_.target[i];
    }
}
EmoteScalarTimelineSink::EmoteScalarTimelineSink(
        std::vector<std::reference_wrapper<EmoteTransitionController>> controllers,
        VariableSetter variable_setter, CommandFlag command_flag)
    : controllers_(std::move(controllers)), variable_setter_(std::move(variable_setter)),
      command_flag_(std::move(command_flag)) {
    if (controllers_.size() > 65536)
        throw std::length_error("E-mote scalar sink exceeds its embedding controller bound");
    for (const auto& controller : controllers_)
        if (controller.get().state().dimension != 1)
            throw std::invalid_argument("E-mote scalar sink requires dimension-one controllers");
}
void EmoteScalarTimelineSink::set_variable(std::string_view name, float value, float duration, float easing) {
    Busy busy(busy_); environment(); finite(value); finite(duration); finite(easing);
    if (!variable_setter_)
        throw std::logic_error("E-mote variable dispatch requires an explicit consumer");
    variable_setter_(name, value, duration, easing);
    environment();
}
bool EmoteScalarTimelineSink::transition_command_flag() const {
    Busy busy(busy_); environment();
    if (!command_flag_)
        throw std::logic_error("E-mote transition command flag requires an explicit provider");
    const bool flag = command_flag_();
    environment();
    return flag;
}
void EmoteScalarTimelineSink::set_transition(std::size_t track, const float& value,
        float duration, float exponent, bool command_flag) {
    Busy busy(busy_); environment();
    auto& controller = controllers_.at(track).get();
    // The table is borrowed, so recheck the scalar invariant if its embedding
    // replaced a controller object between calls. No pointer ownership changes.
    if (controller.state().dimension != 1)
        throw std::invalid_argument("E-mote scalar sink requires dimension-one controllers");
    EmoteTransitionCommand command;
    command.target[0] = value; command.duration = duration; command.exponent = exponent;
    controller.set_command(command, command_flag);
}
EmoteForwardTimeline::EmoteForwardTimeline(std::vector<EmoteTimelineTrack> tracks,
        std::uint32_t flags, float current_frame, EmoteTimelineLimits limits)
    : tracks_(std::move(tracks)), flags_(flags), current_frame_(current_frame) {
    finite(current_frame_);
    if (limits.maximum_tracks > 65536 || limits.maximum_records > 1048576
        || limits.maximum_name_bytes > 16 * 1024 * 1024 || tracks_.size() > limits.maximum_tracks)
        throw std::length_error("E-mote timeline exceeds its declared embedding limits");
    std::size_t records = 0, names = 0;
    for (const auto& track : tracks_) {
        if (track.name.find('\0') != track.name.npos)
            throw std::invalid_argument("E-mote finite track names cannot contain NUL");
        if (!track.logical_count || track.cursor >= track.logical_count
            || std::uint64_t(track.records.size()) < std::uint64_t(track.logical_count) + 1)
            throw std::invalid_argument("E-mote timeline requires explicit count, cursor and following-record storage");
        if (track.records.size() > limits.maximum_records - records
            || track.name.size() > limits.maximum_name_bytes - names)
            throw std::length_error("E-mote timeline records/name capacity exceeded");
        records += track.records.size(); names += track.name.size();
        for (const auto& record : track.records) { finite(record.time); finite(record.value); finite(record.easing); }
    }
}
std::uint32_t EmoteForwardTimeline::cursor(std::size_t track) const { return tracks_.at(track).cursor; }
void EmoteForwardTimeline::forward(float target_frame, bool inclusive, EmoteTimelineSink& sink) {
    Busy busy(busy_); environment(); finite(target_frame);
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        auto& track = tracks_[index];
        if ((flags_ & 4u) && track.flag != 0) continue;
        auto cursor = track.cursor;
        while (cursor < track.logical_count - 1) {
            const auto following = cursor + 1;
            const auto& record = track.records[following];
            if (inclusive ? record.time > target_frame : record.time >= target_frame) break;
            if (record.skip_flag == 0) {
                const float duration = remaining_duration(track.records[std::size_t(cursor) + 2].time, target_frame);
                if (track.flag == 0 && (flags_ & 2u)) {
                    const float exponent = detail::controller_exponent(record.easing);
                    const bool flag = sink.transition_command_flag();
                    environment();
                    sink.set_transition(index, record.value, duration, exponent, flag);
                    environment();
                } else {
                    sink.set_variable(track.name, record.value, duration, record.easing);
                    environment();
                }
            }
            cursor = following;
        }
        track.cursor = cursor;
    }
    current_frame_ = target_frame;
}
} // namespace serica
