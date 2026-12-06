// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_blink.hpp"
#include "psb_state.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <mutex>

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;

using Random = std::array<std::uint32_t, 4>;
std::uint32_t next_word(Random& words) {
    const auto t = words[0] ^ (words[0] << 11);
    const auto next = words[3] ^ (words[3] >> 19) ^ t ^ (t >> 8);
    words = {words[1], words[2], words[3], next};
    return next;
}
Random initial_random_state() {
    // The native singleton is seeded from whole seconds. Bridge snapshots a
    // seed per Player so cloning/restoring one cannot advance a sibling RNG.
    static std::mutex lock;
    static Random seeds{123456789u, 362436069u, 521288629u, static_cast<std::uint32_t>(std::time(nullptr))};
    std::lock_guard<std::mutex> guard(lock);
    return {123456789u, 362436069u, 521288629u, next_word(seeds)};
}

float numeric(const PsbValue& item, const char* name) {
    const auto* v = item.find(name);
    if (!v || (v->kind != Kind::integer && v->kind != Kind::real))
        throw PsbError(PsbErrorCode::invalid, "missing or nonnumeric E-mote eye parameter");
    const auto n = static_cast<float>(v->kind == Kind::integer ? double(v->integer) : v->real);
    if (!std::isfinite(n)) throw PsbError(PsbErrorCode::invalid, "nonfinite E-mote eye parameter");
    return n;
}

bool boolean(const PsbValue& object, const char* key) {
    const auto* v = object.find(key);
    if (!v || v->kind == Kind::null) return false;
    if (v->kind == Kind::boolean) return v->boolean;
    if (v->kind == Kind::integer) return v->integer != 0;
    throw PsbError(PsbErrorCode::invalid, "invalid E-mote eye flag");
}
} // namespace

BlinkControls::BlinkControls(const PsbValue& metadata) {
    const auto* list = metadata.find("eyeControl");
    if (!list || list->kind == Kind::null) return;
    if (list->kind != Kind::array || list->array.size() > 128)
        throw PsbError(PsbErrorCode::invalid, "invalid eye-control list");
    for (const auto& record : list->array) {
        if (!boolean(record, "enabled")) continue;
        const auto* label = record.find("label");
        if (!label || label->kind != Kind::string || label->string.empty())
            throw PsbError(PsbErrorCode::invalid, "invalid eye-control variable name");
        Eye eye{label->string, numeric(record, "beginFrame"), numeric(record, "endFrame"),
                numeric(record, "blinkIntervalMin"), numeric(record, "blinkIntervalMax"),
                numeric(record, "blinkFrameCount")};
        if (!(eye.end > eye.begin) || !(eye.duration > 0) || eye.minimum < 0 ||
            eye.maximum < eye.minimum || eye.maximum <= 0 ||
            !std::isfinite(eye.end - eye.begin) || std::trunc(eye.begin) != eye.begin ||
            std::trunc(eye.end) != eye.end)
            throw PsbError(PsbErrorCode::unsupported, "unsupported eye-control interval");
        eye.position = eye.begin;
        eye.active = boolean(record, "blinkEnabled");
        if (eyes_.empty()) random_ = initial_random_state();
        eye.next_interval(random_);
        eyes_.push_back(std::move(eye));
    }
}

void BlinkControls::Eye::next_interval(Random& random) {
    const float fraction = static_cast<float>(next_word(random) & 0x7fffffu) * 0x1p-23f;
    timer = minimum + (maximum - minimum) * fraction;
}

void BlinkControls::Eye::advance(float dt, Random& random) {
    if (!active) return;
    // ProcessEye branches back to the blink dispatch on a phase boundary
    // with the original dt, including the first closing and opening steps.
    for (unsigned transitions = 0; transitions < 128; ++transitions) {
        switch (phase) {
        case Phase::interval:
            timer -= dt;
            if (timer > 0) return;
            phase = Phase::closing;
            break;
        case Phase::closing:
            position += ((dt * 2.5f) / duration) * (end - begin);
            if (position < end) return;
            position = end;
            timer = duration / 5.f;
            phase = Phase::hold;
            break;
        case Phase::hold:
            timer -= dt;
            if (timer > 0) return;
            phase = Phase::opening;
            next_interval(random);
            break;
        case Phase::opening:
            position -= ((dt * 2.5f) / duration) * (end - begin);
            if (position > begin) return;
            position = begin;
            phase = Phase::interval;
            break;
        }
    }
    throw PsbError(PsbErrorCode::limit, "eye-control phase advance exceeds bounded work");
}

float BlinkControls::Eye::sample(float authored) const noexcept {
    if (authored < begin || authored > end) return authored;
    return authored + (end - authored) * (position - begin) / (end - begin);
}

void BlinkControls::advance(float frames) {
    if (!std::isfinite(frames) || frames < 0)
        throw PsbError(PsbErrorCode::invalid, "invalid eye-control advance");
    if (!frames || eyes_.empty()) return;
    const auto can_spin = [&](const Eye& eye) {
        return eye.active && frames >= eye.minimum && frames >= eye.duration / 2.5f;
    };
    if (std::none_of(eyes_.begin(), eyes_.end(), can_spin)) {
        for (auto& eye : eyes_) eye.advance(frames, random_);
        return;
    }
    auto staged = *this;
    for (auto& eye : staged.eyes_) eye.advance(frames, staged.random_);
    *this = std::move(staged);
}

bool BlinkControls::enabled() const noexcept {
    return std::any_of(eyes_.begin(), eyes_.end(), [](const Eye& eye) { return eye.active; });
}

void BlinkControls::set_enabled(bool enabled) {
    for (auto& eye : eyes_) {
        if (eye.active == enabled) continue;
        eye.active = enabled;
        if (!enabled) {
            eye.phase = Phase::interval;
            eye.position = eye.begin;
            eye.next_interval(random_);
        }
    }
}

float BlinkControls::value(std::string_view name, float authored) const noexcept {
    const auto found = std::find_if(eyes_.rbegin(), eyes_.rend(),
        [&](const Eye& eye) { return eye.label == name; });
    return found == eyes_.rend() ? authored : found->sample(authored);
}

void BlinkControls::apply(std::map<std::string, float, std::less<>>& variables) const {
    // ProgressEyeControl publishes the last matching controller to the map.
    // Only apply its envelope once if there are duplicate authored labels.
    for (auto& item : variables) item.second = value(item.first, item.second);
    for (auto it = eyes_.rbegin(); it != eyes_.rend(); ++it)
        if (!variables.count(it->label)) variables.emplace(it->label, it->sample(it->begin));
}
PsbValue BlinkControls::state() const {
    PsbValue snapshot = state::object(), random = state::list(), rows = state::list();
    for (std::uint32_t word : random_) random.array.push_back(state::number(word));
    for (const auto& eye : eyes_) {
        PsbValue row = state::object();
        row.object = {{"label", state::text(eye.label)}, {"active", state::number(eye.active)},
                      {"phase", state::number(static_cast<unsigned>(eye.phase))},
                      {"position", state::number(eye.position)}, {"timer", state::number(eye.timer)}};
        PsbValue model = state::list();
        for (float n : {eye.begin, eye.end, eye.minimum, eye.maximum, eye.duration})
            model.array.push_back(state::number(n));
        row.object.emplace("model", std::move(model));
        rows.array.push_back(std::move(row));
    }
    snapshot.object.emplace("random", std::move(random));
    snapshot.object.emplace("eyes", std::move(rows));
    return snapshot;
}

void BlinkControls::restore(const PsbValue& snapshot) {
    const auto& random = state::field(snapshot, "random");
    const auto& rows = state::field(snapshot, "eyes");
    if (random.kind != Kind::array || random.array.size() != random_.size() ||
        rows.kind != Kind::array || rows.array.size() != eyes_.size())
        throw std::invalid_argument("blink state has a different controller layout");
    auto copy = *this;
    for (unsigned i = 0; i < copy.random_.size(); ++i) copy.random_[i] = state::integer(random.array[i]);
    if (std::all_of(copy.random_.begin(), copy.random_.end(), [](auto n) { return n == 0; }))
        throw std::invalid_argument("invalid all-zero blink random state");
    for (std::size_t i = 0; i < eyes_.size(); ++i) {
        const auto& row = rows.array[i];
        auto& eye = copy.eyes_[i];
        const auto& label = state::field(row, "label");
        if (label.kind != Kind::string || label.string != eye.label)
            throw std::invalid_argument("blink state label does not match its model");
        const auto& layout = state::field(row, "model");
        const std::array<float,5> expected{eye.begin,eye.end,eye.minimum,eye.maximum,eye.duration};
        if (layout.kind != Kind::array || layout.array.size() != expected.size())
            throw std::invalid_argument("invalid blink model layout");
        for (std::size_t n = 0; n < expected.size(); ++n)
            if (state::finite(layout.array[n]) != expected[n])
                throw std::invalid_argument("blink state belongs to another model configuration");
        eye.active = state::flag(state::field(row, "active"));
        eye.phase = static_cast<Phase>(state::integer(state::field(row, "phase"), 3));
        eye.position = state::finite(state::field(row, "position"));
        eye.timer = state::finite(state::field(row, "timer"));
        if (eye.position < eye.begin || eye.position > eye.end ||
            (eye.phase == Phase::interval && eye.position != eye.begin) ||
            (eye.phase == Phase::hold && eye.position != eye.end) ||
            (!eye.active && eye.phase != Phase::interval))
            throw std::invalid_argument("invalid blink envelope state for this model");
    }
    *this = std::move(copy);
}

} // namespace serica::psb

