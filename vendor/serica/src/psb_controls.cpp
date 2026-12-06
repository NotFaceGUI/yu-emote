// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_controls.hpp"
#include "psb_state.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;
float numeric(const PsbValue* v) {
    if (!v || v->kind == Kind::null) return 0;
    if (v->kind == Kind::boolean) return v->boolean ? 1.f : 0.f;
    return state::finite(*v);
}
void require(bool ok) {
    if (!ok) throw PsbError(PsbErrorCode::invalid, "invalid PSB playback control");
}
const std::string& label(const PsbValue& row) {
    const auto& name = state::field(row, "label");
    require(name.kind == Kind::string && !name.string.empty() && name.string.size() <= 4096 &&
            name.string.find('\0') == std::string::npos);
    return name.string;
}
void array(const PsbValue& v, std::size_t cap) {
    require(v.kind == Kind::array && v.array.size() <= cap);
}
int selected_index(float v) {
    require(std::isfinite(v));
    if (v >= 0x1p31f) return std::numeric_limits<int>::max();
    if (v <= -0x1p31f) return std::numeric_limits<int>::min();
    return static_cast<int>(v);
}
int state_index(const PsbValue& v) {
    require(v.kind == Kind::integer || v.kind == Kind::real);
    const double n = v.kind == Kind::integer ? static_cast<double>(v.integer) : v.real;
    require(n >= std::numeric_limits<int>::min() && n <= std::numeric_limits<int>::max() && n == std::trunc(n));
    return static_cast<int>(n);
}

std::int32_t initial_mouth_form(const PsbValue* value) {
    if (!value) return 0;
    if (value->kind == Kind::boolean) return value->boolean;
    if (value->kind == Kind::integer) {
        const auto low = static_cast<std::uint32_t>(value->integer);
        return low <= INT32_MAX ? static_cast<std::int32_t>(low) :
            static_cast<std::int32_t>(static_cast<std::int64_t>(low) - (INT64_C(1) << 32));
    }
    if (value->kind != Kind::real || std::isnan(value->real)) return 0;
    return static_cast<std::int32_t>(std::clamp(value->real, double(INT32_MIN), double(INT32_MAX)));
}
}

MouthControls::MouthControls(const PsbValue* definitions) {
    if (!definitions || definitions->kind == Kind::null) return;
    array(*definitions, 4096);
    for (const auto& row : definitions->array) {
        if (!numeric(row.find("enabled"))) continue;
        const auto* name = row.find("talkLabel");
        if (name && name->kind != Kind::null)
            require(name->kind == Kind::string && name->string.size() <= 4096 &&
                    name->string.find('\0') == std::string::npos);
        EmoteTransitionState scalar;
        scalar.dimension = 1;
        Pair pair{label(row), name ? name->string : std::string{}, initial_mouth_form(row.find("beginFrame")),
            EmoteTransitionController(scalar, [](float base, float exponent) { return std::pow(base, exponent); })};
        by_name_.emplace(pair.form_name, pairs_.size());
        if (!pair.talk_name.empty()) by_name_.emplace(pair.talk_name, pairs_.size());
        pairs_.push_back(std::move(pair));
    }
}

void MouthControls::command(std::string_view name, const EmoteTransitionCommand& cmd, bool append) {
    const auto binding = by_name_.find(name);
    if (binding == by_name_.end()) throw std::logic_error("unregistered PSB mouth receiver");
    auto& pair = pairs_[binding->second];
    if (pair.form_name == name)
        pair.form = selected_index(cmd.target[0]);
    else
        pair.talk.set_command_impl(cmd, append, true);
}

void MouthControls::process(float frames) {
    for (auto& pair : pairs_) {
        if (!pair.talk.state().state && !pair.talk.queued_commands()) continue;
        float sample;
        pair.talk.process(frames, &sample, 1);
    }
}

void MouthControls::publish(std::map<std::string, float, std::less<>>& buffer) const {
    for (const auto& pair : pairs_) {
        buffer[pair.form_name] = static_cast<float>(pair.form);
        if (!pair.talk_name.empty()) buffer[pair.talk_name] = pair.talk.state().current[0];
    }
}

void MouthControls::skip() {
    for (auto& pair : pairs_) pair.talk.skip();
}

void MouthControls::assign_controls(const MouthControls& source) {
    for (const auto& from : source.pairs_) {
        const auto to = std::find_if(pairs_.begin(), pairs_.end(),
            [&](const Pair& dest) { return dest.form_name == from.form_name; });
        if (to == pairs_.end()) continue;
        to->form = from.form;
        to->talk = from.talk;
    }
}

PsbValue MouthControls::state() const {
    auto result = state::list();
    for (const auto& pair : pairs_) {
        auto row = state::object();
        row.object = {{"label", state::text(pair.form_name)}, {"talkLabel", state::text(pair.talk_name)},
                      {"form", state::number(pair.form)}, {"talk", transition_state(pair.talk)}};
        result.array.push_back(std::move(row));
    }
    return result;
}

void MouthControls::restore(const PsbValue& saved) {
    array(saved, pairs_.size());
    require(saved.array.size() == pairs_.size());
    for (std::size_t i = 0; i < pairs_.size(); ++i) {
        auto& pair = pairs_[i];
        const auto& row = saved.array[i];
        const auto& talk_name = state::field(row, "talkLabel");
        require(label(row) == pair.form_name && talk_name.kind == Kind::string && talk_name.string == pair.talk_name);
        auto envelope = transition_from_state(state::field(row, "talk"));
        require(envelope.state().dimension == 1);
        pair.form = state_index(state::field(row, "form"));
        pair.talk = std::move(envelope);
    }
}

OrbitControls::OrbitControls(const PsbValue* list) {
    if (!list || list->kind == Kind::null) return;
    array(*list, 4096);
    std::size_t remaining = 65536;
    for (const auto& row : list->array) {
        if (!numeric(row.find("enabled"))) continue;
        Orbit orbit;
        orbit.label = label(row);
        orbit.interval = numeric(row.find("interval"));
        orbit.tween = numeric(row.find("tween")) != 0;
        const auto& frames = state::field(row, "orbitFrameList");
        array(frames, remaining);
        require(orbit.interval > 0 && !frames.array.empty());
        remaining -= frames.array.size();
        for (const auto& v : frames.array) orbit.frames.push_back(numeric(&v));
        items_.push_back(std::move(orbit));
    }
}
void OrbitControls::advance(float delta, const std::function<void(const std::string&,float,float)>& write) {
    for (auto& orbit : items_) {
        const auto count = orbit.frames.size();
        const float n = static_cast<float>(count);
        auto index_at = [&](float phase) {
            const float scaled = phase * n / orbit.interval;
            require(std::isfinite(scaled) && scaled >= 0);
            return static_cast<std::size_t>(std::min(scaled, n - 1));
        };
        std::size_t index = 0;
        if (orbit.first) {
            orbit.phase = 0;
            orbit.first = false;
        } else {
            const auto previous = index_at(orbit.phase);
            orbit.phase = std::fmod(orbit.phase + delta, orbit.interval);
            index = index_at(orbit.phase);
            if (index == previous) continue;
        }
        const float duration = orbit.tween
            ? (orbit.interval / n) * static_cast<float>(index + 1) - orbit.phase : 0.f;
        write(orbit.label, orbit.frames[index], duration);
    }
}
PsbValue OrbitControls::state() const {
    auto list = state::list();
    for (const auto& o : items_) {
        auto row = state::object(), frames = state::list();
        for (float f : o.frames) frames.array.push_back(state::number(f));
        row.object = {{"enabled",state::number(1)},{"label",state::text(o.label)},
            {"interval",state::number(o.interval)},{"tween",state::number(o.tween)},
            {"orbitFrameList",std::move(frames)},{"first",state::number(o.first)},{"phase",state::number(o.phase)}};
        list.array.push_back(std::move(row));
    }
    return list;
}
void OrbitControls::restore(const PsbValue& saved) {
    OrbitControls staged(&saved);
    require(staged.items_.size() == saved.array.size() && saved.kind == Kind::array);
    for (std::size_t i = 0; i < staged.items_.size(); ++i) {
        auto& o = staged.items_[i];
        o.first = state::flag(state::field(saved.array[i], "first"));
        o.phase = state::finite(state::field(saved.array[i], "phase"));
        require(o.phase >= 0 && o.phase < o.interval && (!o.first || o.phase == 0));
    }
    items_.swap(staged.items_);
}

void SelectorControls::Selector::select(int value, float duration, float exponent, ScalarChannels& channels) {
    playback.value = value;
    for (std::size_t i = 0; i < options.size(); ++i) {
        const auto& option = options[i];
        if (option.receiver.empty()) continue;
        auto& child = channels.at(option.receiver);
        const float target = static_cast<int>(i) == value ? option.on : option.off;
        float sample = 0;
        child.process(0, &sample, 1);
        if (!child.state().state && !child.queued_commands() && std::abs(sample - target) < 0x1p-23f) continue;
        const float span = option.on - option.off;
        const float frames = duration > 0 && span != 0 ? std::abs((sample-target)/span)*duration : 0.f;
        child.set_command({{target},frames,exponent},false);
    }
}
void SelectorControls::initialize(const PsbValue* list, const std::set<std::string,std::less<>>& transitions,
                                  ScalarChannels& channels) {
    if (!list || list->kind == Kind::null) return;
    array(*list,4096);
    std::size_t remaining = 65536;
    for (const auto& row : list->array) {
        if (!numeric(row.find("enabled"))) continue;
        Selector selector;
        selector.label = label(row);
        if (const auto* options = row.find("optionList"); options && options->kind != Kind::null) {
            array(*options,remaining);
            remaining -= options->array.size();
            for (const auto& entry : options->array) {
                const auto& name = label(entry);
                Option opt{{},numeric(entry.find("offValue")),numeric(entry.find("onValue"))};
                if (transitions.count(name)) {
                    opt.receiver = name;
                    owned_.insert(name);
                }
                selector.options.push_back(std::move(opt));
            }
        }
        selector.select(0,0,1,channels);
        by_name_.emplace(selector.label, selectors_.size());
        selectors_.push_back(std::move(selector));
    }
}
bool SelectorControls::animating(std::string_view name) const {
    auto it = by_name_.find(name);
    if (it == by_name_.end()) return false;
    const auto& p = selectors_[it->second].playback;
    return p.running || !p.pending.empty();
}
void SelectorControls::command(std::string_view name, float value, float duration, float exponent,
                              bool append, ScalarChannels& channels) {
    const auto idx = selected_index(value);
    const auto found = by_name_.find(name);
    if (found == by_name_.end()) return;
    auto& selector = selectors_[found->second];
    auto& p = selector.playback;
    if (!append || duration <= 0) {
        p.pending.clear();
        p.running = false;
    }
    if (duration <= 0) {
        selector.select(idx, 0, 1, channels);
        return;
    }
    require(std::isfinite(1.f / duration));
    if (p.pending.size() >= 1024) throw PsbError(PsbErrorCode::limit,"PSB selector queue limit");
    p.pending.push_back({idx,duration,exponent});
}
void SelectorControls::process(float frames, ScalarChannels& channels) {
    for (auto& selector : selectors_) {
        auto& p = selector.playback;
        while (p.running || !p.pending.empty()) {
            if (!p.running) {
                const auto c = p.pending.front();
                p.pending.pop_front();
                selector.select(c.value, c.duration, c.exponent, channels);
                p.rate = 1.f/c.duration;
                p.phase = 0;
                p.running = true;
            }
            p.phase += frames*p.rate;
            if (p.phase-1.f < -0.0001f) break;
            p.phase = 1;
            p.running = false;
        }
        channels.at(selector.label).set_command({{static_cast<float>(p.value)},0,1},false);
    }
}
void SelectorControls::skip(ScalarChannels& channels) {
    for (auto& selector : selectors_) {
        auto& p = selector.playback;
        if (!p.pending.empty() || p.running) {
            selector.select(p.pending.empty() ? p.value : p.pending.back().value,0,1,channels);
            p.pending.clear();
            p.running = false;
        }
    }
}
void SelectorControls::assign_controls(const SelectorControls& source) {
    for (auto& selector : selectors_) {
        auto it = source.by_name_.find(selector.label);
        if (it != source.by_name_.end()) selector.playback=source.selectors_[it->second].playback;
    }
}
PsbValue SelectorControls::state() const {
    auto list = state::list();
    for (const auto& selector : selectors_) {
        const auto& p = selector.playback;
        auto row = state::object(), queue = state::list();
        for (const auto& c : p.pending) {
            auto cmd = state::list();
            cmd.array = {state::number(c.value),state::number(c.duration),state::number(c.exponent)};
            queue.array.push_back(std::move(cmd));
        }
        row.object = {{"label",state::text(selector.label)},{"value",state::number(p.value)},
            {"running",state::number(p.running)},{"rate",state::number(p.rate)},{"phase",state::number(p.phase)},
            {"queue",std::move(queue)}};
        list.array.push_back(std::move(row));
    }
    return list;
}
void SelectorControls::restore(const PsbValue& saved) {
    array(saved, selectors_.size());
    require(saved.array.size() == selectors_.size());
    for (std::size_t i = 0; i < selectors_.size(); ++i) {
        const auto& row = saved.array[i];
        require(label(row) == selectors_[i].label);
        Playback p;
        p.value = state_index(state::field(row,"value"));
        p.running = state::flag(state::field(row,"running"));
        p.rate = state::finite(state::field(row,"rate"));
        p.phase = state::finite(state::field(row,"phase"));
        require(p.phase >= 0 && p.phase <= 1 && p.rate >= 0 && (!p.running || (p.rate > 0 && p.phase < 1)));
        const auto& queue = state::field(row,"queue");
        array(queue,1024);
        for (const auto& row : queue.array) {
            require(row.kind == Kind::array && row.array.size()==3);
            Command c{state_index(row.array[0]),state::finite(row.array[1]),state::finite(row.array[2])};
            require(c.duration > 0 && std::isfinite(1.f/c.duration) && c.exponent > 0);
            p.pending.push_back(c);
        }
        selectors_[i].playback = std::move(p);
    }
}
}
