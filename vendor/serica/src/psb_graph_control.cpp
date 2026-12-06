// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_graph_control.hpp"
#include "psb_state.hpp"
#include <algorithm>
#include <cmath>
#include <set>

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;
void check(bool condition) {
    if (!condition) throw PsbError(PsbErrorCode::invalid, "invalid E-mote eye or eyebrow graph");
}
void length(const PsbValue& array, std::size_t maximum) {
    check(array.kind == Kind::array);
    if (array.array.size() > maximum) throw PsbError(PsbErrorCode::limit, "E-mote expression graph limit");
}
}

struct GraphControl::Layout {
    float initial = 0;
    std::vector<Segment> edges;
    std::vector<std::vector<float>> nodes;
    const Segment* edge(float value) const {
        const auto found = std::find_if(edges.begin(), edges.end(), [value](const Segment& e) {
            return e.first <= value && value <= e.second;
        });
        return found == edges.end() ? nullptr : &*found;
    }
    void route(float from, float target, std::deque<Segment>& result, float& distance) const {
        std::deque<Segment> path;
        std::vector<float> previous;
        std::set<float> passed;
        const auto* destination = edge(target);
        const auto* current = edge(from);
        float at = from, cost = 0, best = 99999.f;
        bool right = true;
        unsigned candidates = 0;
        // SearchRoutes keeps its visited frame values across alternative paths.
        // After a failure it backs up and tries the same end at the predecessor.
        for (std::size_t count = 0; current && destination; ++count) {
            if (count >= 65536) throw PsbError(PsbErrorCode::limit, "E-mote graph search limit");
            if (current == destination) {
                const float length = cost + std::abs(target-at);
                if (length < best) {
                    best = length;
                    result = path;
                    result.emplace_back(at,target);
                }
                if (++candidates == 10 || previous.empty()) break;
                passed.erase(current->first);
                passed.erase(current->second);
                path.clear();
                previous.clear();
                cost = 0;
                at = from;
                current = edge(from);
                right = true;
                continue;
            }
            float departure = right ? current->second : current->first;
            const auto exact = std::find_if(nodes.begin(),nodes.end(),[&](const auto& group) {
                return std::find(group.begin(),group.end(),departure) != group.end();
            });
            auto next = [&](const auto& group) {
                const auto point = std::find_if(group.begin(),group.end(),[&](float f){ return !passed.count(f); });
                return point == group.end() ? -1.f : *point;
            };
            float arrival = -1;
            if (exact != nodes.end()) {
                passed.insert(departure);
                arrival = next(*exact);
            }
            if (arrival == -1 && !previous.empty()) {
                at = previous.back();
                previous.pop_back();
                cost -= std::abs(path.back().second-path.back().first);
                path.pop_back();
                current = edge(at);
                continue;
            }
            if (arrival == -1 && right) { right = false; continue; }
            if (arrival == -1) {
                const auto interior = std::find_if(nodes.begin(),nodes.end(),[&](const auto& group) {
                    return std::any_of(group.begin(),group.end(),[&](float f) {
                        return f >= current->first && f <= current->second;
                    });
                });
                if (interior == nodes.end()) break;
                departure = next(*interior);
                passed.insert(departure);
                arrival = next(*interior);
                if (arrival == -1) break;
            }
            passed.insert(arrival);
            previous.push_back(at);
            path.emplace_back(at,departure);
            cost += std::abs(departure-at);
            at = arrival;
            current = edge(at);
        }
        if (result.empty()) { result.emplace_back(target,target); distance = 0; }
        else distance = best;
    }
};

GraphControl::GraphControl(const PsbValue& row) {
    auto layout = std::make_shared<Layout>();
    if (const auto* begin = row.find("beginFrame")) layout->initial = std::trunc(state::finite(*begin));
    if (const auto* edges = row.find("edge"); edges && edges->kind != Kind::null) {
        length(*edges,4096);
        for (const auto& item : edges->array) {
            check(item.kind == Kind::array && item.array.size() >= 2);
            layout->edges.emplace_back(state::finite(item.array[0]),state::finite(item.array[1]));
        }
    }
    if (const auto* nodes = row.find("node"); nodes && nodes->kind != Kind::null) {
        length(*nodes,4096);
        std::size_t remaining = 65536;
        for (const auto& item : nodes->array) {
            length(item,remaining);
            remaining -= item.array.size();
            auto& group = layout->nodes.emplace_back();
            for (const auto& v : item.array) group.push_back(state::finite(v));
        }
    }
    layout_ = std::move(layout);
}
float GraphControl::initial() const noexcept { return layout_->initial; }

void GraphControl::command(float& value,float target,float duration,float exponent,bool append) {
    check(std::isfinite(target) && std::isfinite(duration) && std::isfinite(exponent) && exponent > 0);
    if (duration <= 0) {
        pending_.clear(); segments_.clear(); on_segment_ = false; value = target;
        return;
    }
    if (!append && on_segment_ && segments_.back().second == target) {
        const float remaining = (1.f-std::pow(travelled_/total_,1.f/exponent_))/rate_;
        if (remaining < duration) return;
    }
    check(std::isfinite(1.f/duration));
    if (append && pending_.size() >= 1024) throw PsbError(PsbErrorCode::limit,"E-mote expression command limit");
    if (!append) { segments_.clear(); pending_.clear(); on_segment_ = false; }
    pending_.push_back({target,duration,exponent});
}
void GraphControl::process(float& value,float frames) {
    while (running()) {
        if (segments_.empty()) {
            const auto c = pending_.front();
            layout_->route(value,c.target,segments_,total_);
            pending_.pop_front();
            travelled_ = 0;
            exponent_ = c.exponent;
            rate_ = 1.f/c.duration;
        }
        const auto [start,end] = segments_.front();
        if (!on_segment_) {
            value = start;
            if (start == end) { segments_.pop_front(); continue; }
            on_segment_ = true;
        }
        const float dir = end >= start ? 1.f : -1.f;
        const float projected = total_*std::pow(std::pow(travelled_/total_,1.f/exponent_)+rate_*frames,exponent_);
        const float delta = projected-travelled_;
        const float sample = value+dir*delta;
        check(std::isfinite(sample));
        if (dir*(sample-end) < -0.0001f) {
            value = sample;
            travelled_ += delta;
            return;
        }
        // The native state machine re-enters the next segment with the same
        // delta-time. Its distance correction compensates for endpoint overshoot.
        travelled_ += dir*(end-sample);
        value = end;
        segments_.pop_front();
        on_segment_ = false;
    }
}
void GraphControl::skip(float& value) {
    if (!pending_.empty()) value = pending_.back().target;
    else if (!segments_.empty()) value = segments_.back().second;
    pending_.clear(); segments_.clear(); on_segment_ = false;
}
void GraphControl::assign_playback(const GraphControl& other) {
    auto layout = layout_;
    *this = other;
    layout_ = std::move(layout);
}
PsbValue GraphControl::state() const {
    auto out = state::object(), commands = state::list(), segments = state::list();
    for (const auto& cmd : pending_) {
        auto row = state::list();
        row.array = {state::number(cmd.target),state::number(cmd.duration),state::number(cmd.exponent)};
        commands.array.push_back(std::move(row));
    }
    for (const auto& edge : segments_) {
        auto row = state::list();
        row.array = {state::number(edge.first),state::number(edge.second)};
        segments.array.push_back(std::move(row));
    }
    out.object = {{"commands",std::move(commands)},{"segments",std::move(segments)},
        {"on_segment",state::number(on_segment_)},{"total",state::number(total_)},
        {"travelled",state::number(travelled_)},{"rate",state::number(rate_)},{"exponent",state::number(exponent_)}};
    return out;
}
void GraphControl::restore(const PsbValue& saved) {
    GraphControl trial(*this);
    trial.pending_.clear(); trial.segments_.clear();
    const auto& commands = state::field(saved,"commands");
    length(commands,1024);
    for (const auto& row : commands.array) {
        check(row.kind == Kind::array && row.array.size() == 3);
        Command c{state::finite(row.array[0]),state::finite(row.array[1]),state::finite(row.array[2])};
        check(c.duration > 0 && std::isfinite(1.f/c.duration) && c.exponent > 0);
        trial.pending_.push_back(c);
    }
    const auto& segments = state::field(saved,"segments");
    length(segments,65536);
    for (const auto& row : segments.array) {
        check(row.kind == Kind::array && row.array.size() == 2);
        trial.segments_.emplace_back(state::finite(row.array[0]),state::finite(row.array[1]));
    }
    trial.total_ = state::finite(state::field(saved,"total"));
    trial.travelled_ = state::finite(state::field(saved,"travelled"));
    trial.rate_ = state::finite(state::field(saved,"rate"));
    trial.exponent_ = state::finite(state::field(saved,"exponent"));
    trial.on_segment_ = state::flag(state::field(saved,"on_segment"));
    check(trial.total_ >= 0 && trial.rate_ >= 0 && trial.exponent_ > 0 &&
          (trial.segments_.empty() ? !trial.on_segment_ :
          (trial.on_segment_ && trial.rate_ > 0 && trial.total_ > 0 &&
           trial.segments_.front().first != trial.segments_.front().second)));
    *this = std::move(trial);
}
}
