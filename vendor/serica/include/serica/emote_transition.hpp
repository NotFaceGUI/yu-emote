// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace serica {
namespace psb { class MouthControls; }
// Explicit embedding state, not inferred native constructor defaults or a wire
// layout. Only the selected dimension (0..4) participates in value operations.
struct EmoteTransitionState {
    std::uint32_t dimension = 0;
    std::uint32_t state = 0;
    std::array<float, 4> current{}, start{}, target{};
    float progress = 0, inverse_duration = 0, exponent = 1;
};
struct EmoteTransitionCommand {
    std::array<float, 4> target{}; // Inline values, never a pointer to another array.
    float duration = 1;
    float exponent = 1;
};
struct EmoteTransitionLimits { std::size_t maximum_commands = 1024; };
using EmoteTransitionPower = std::function<float(float, float)>;

// ProcessTransition/epSkip/epSetCommand leaf consumers for finite embedding state.
// No native allocator, queue block layout, timeline producer/scheduler or
// implicit Player implementation is supplied. Calls are serial; power must not
// reenter this controller. Empty power explicitly rejects interpolation.
class EmoteTransitionController final {
public:
    EmoteTransitionController(EmoteTransitionState initial,
        EmoteTransitionPower power, EmoteTransitionLimits limits = {});
    // Admission is an embedding operation, not the native epSetCommand policy.
    // Duration must be finite/nonzero with finite binary32 reciprocal. A negative
    // finite duration is not silently clamped or replaced.
    void queue_command(EmoteTransitionCommand command);
    // Finite epSetCommand policy: nonpositive duration immediately sets current
    // and clears queue/state; positive append preserves state; positive replace
    // may be a target-byte/strict-remaining-duration no-op. No implicit process.
    // A true no-op needs no enqueue capacity or reciprocal. Otherwise all finite
    // arithmetic/capacity checks precede mutation (Bridge admission policy).
    // Replacement clears before allocation: allocation failure may leave the
    // cleared queue/state, while unrelated state fields remain unchanged.
    void set_command(EmoteTransitionCommand command, bool append);
    void process(float delta, float* output, std::size_t output_count);
    void skip();
    const EmoteTransitionState& state() const noexcept { return state_; }
    std::size_t queued_commands() const noexcept { return commands_.size(); }
    const std::deque<EmoteTransitionCommand>& commands() const noexcept { return commands_; }
private:
    friend class psb::MouthControls;
    void set_command_impl(EmoteTransitionCommand command, bool append, bool scalar_equality);
    EmoteTransitionState state_;
    EmoteTransitionPower power_;
    EmoteTransitionLimits limits_;
    std::deque<EmoteTransitionCommand> commands_;
    bool busy_ = false;
};

struct EmoteTimelineRecord {
    float time = 0;
    std::uint8_t skip_flag = 0;
    float value = 0, easing = 0;
};
struct EmoteTimelineTrack {
    std::string name;
    std::uint8_t flag = 0;
    std::uint32_t logical_count = 0;
    std::uint32_t cursor = 0;
    // Caller MUST provide at least logical_count+1 records. The extra following
    // entry is explicit input, not a fabricated native sentinel/default zero.
    std::vector<EmoteTimelineRecord> records;
};
struct EmoteTimelineLimits {
    std::size_t maximum_tracks = 1024;
    std::size_t maximum_records = 65536; // Aggregate storage including lookahead.
    std::size_t maximum_name_bytes = 1 << 20;
};
class EmoteTimelineSink {
public:
    virtual ~EmoteTimelineSink() = default;
    virtual void set_variable(std::string_view name, float value, float duration, float easing) = 0;
    virtual bool transition_command_flag() const = 0;
    // value is a call-only reference to stable owned record storage. This leaf
    // API guarantees one scalar, not an unproved multi-component native track.
    virtual void set_transition(std::size_t track, const float& value,
        float duration, float exponent, bool command_flag) = 0;
};
// A concrete scalar consumer, not a substitute SDK/Player or variable formula.
// Entries map physical track indices to borrowed dimension-one controllers;
// those controllers must outlive this serial, non-reentrant sink. A missing
// entry/callback explicitly rejects the corresponding operation. Callbacks may
// not destroy the sink/controllers; their completed effects are not rolled back.
class EmoteScalarTimelineSink final : public EmoteTimelineSink {
public:
    using VariableSetter = std::function<void(std::string_view, float, float, float)>;
    using CommandFlag = std::function<bool()>;
    EmoteScalarTimelineSink(
        std::vector<std::reference_wrapper<EmoteTransitionController>> controllers,
        VariableSetter variable_setter, CommandFlag command_flag);
    void set_variable(std::string_view name, float value, float duration, float easing) override;
    bool transition_command_flag() const override;
    void set_transition(std::size_t track, const float& value,
        float duration, float exponent, bool command_flag) override;
private:
    std::vector<std::reference_wrapper<EmoteTransitionController>> controllers_;
    VariableSetter variable_setter_;
    CommandFlag command_flag_;
    mutable bool busy_ = false;
};
// Forward-only finite coordinate consumer with explicit storage invariants.
// Inputs are privately owned and immutable; only cursors/current_frame change.
// A throwing sink leaves prior tracks committed, the failing track's cursor
// unchanged, and current_frame unchanged. Completed sink effects are not undone.
class EmoteForwardTimeline final {
public:
    EmoteForwardTimeline(std::vector<EmoteTimelineTrack> tracks, std::uint32_t flags,
        float current_frame, EmoteTimelineLimits limits = {});
    void forward(float target_frame, bool inclusive, EmoteTimelineSink& sink);
    std::uint32_t cursor(std::size_t track) const;
    float current_frame() const noexcept { return current_frame_; }
    std::uint32_t flags() const noexcept { return flags_; }
    void suppress_instant_tracks() noexcept { flags_ |= 4u; }
    std::size_t track_count() const noexcept { return tracks_.size(); }
    const std::vector<EmoteTimelineTrack>& tracks() const noexcept { return tracks_; }
private:
    std::vector<EmoteTimelineTrack> tracks_;
    std::uint32_t flags_;
    float current_frame_;
    bool busy_ = false;
};
} // namespace serica
