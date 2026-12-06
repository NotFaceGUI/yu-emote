// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_wind.hpp"
#include "emote_easing.hpp"
#include "psb_solver_state.hpp"
#include "serica/psb_document.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>
#include <mutex>
#include <utility>

namespace serica::psb {
namespace {
constexpr float turn = 0x1.921fb6p+2f, half_turn = 0x1.921fb6p+1f;
constexpr float finish_threshold = -0x1.a36e2ep-14f;
void require_finite(float value) {
    if (!std::isfinite(value)) throw PsbError(PsbErrorCode::invalid, "non-finite E-mote force input");
}
float wrapped(float angle) {
    require_finite(angle);
    // The native receiver repeatedly adds/subtracts a binary32 turn. Bound
    // this work before the first subtraction, including huge finite inputs.
    if (std::abs(angle) > turn * 4096)
        throw PsbError(PsbErrorCode::limit, "E-mote rotation exceeds wrapping budget");
    while (angle < 0) angle += turn;
    while (angle >= turn) angle -= turn;
    return angle;
}
}

void Rotation::set(float radians, float duration, float easing, bool append) {
    const float value = wrapped(radians);
    require_finite(duration);
    require_finite(easing);
    if (duration <= 0) {
        current_ = value;
        commands_.clear();
        running_ = false;
        return;
    }
    if (!append && running_ && wrapped(end_) == value && (1.f - progress_) / rate_ < duration) return;
    const float reciprocal = 1.f / duration;
    require_finite(reciprocal);
    const float exponent = detail::controller_exponent(easing);
    const Command command{value,reciprocal,exponent};
    if (append) {
        if (commands_.size() >= 1024) throw PsbError(PsbErrorCode::limit, "E-mote rotation command budget exceeded");
        commands_.push_back(command);
    } else {
        std::deque<Command> next{command};
        commands_.swap(next);
        running_ = false;
    }
}
void Rotation::advance(float frames) {
    require_finite(frames);
    if (frames < 0) throw PsbError(PsbErrorCode::invalid, "negative E-mote rotation step");
    for (;;) {
        if (!running_) {
            if (commands_.empty()) return;
            const auto command=commands_.front();
            commands_.pop_front();
            begin_ = current_;
            end_ = command.target;
            if (end_ - begin_ > half_turn) end_ -= turn;
            else if (begin_ - end_ > half_turn) end_ += turn;
            progress_ = 0;
            rate_ = command.rate;
            exponent_ = command.exponent;
            running_ = true;
        }
        progress_ += rate_ * frames;
        if (progress_ - 1.f < finish_threshold) {
            current_ = wrapped(begin_ + (end_ - begin_) * std::pow(progress_, exponent_));
            return;
        }
        current_ = wrapped(end_);
        running_ = false;
        // ProcessRotate reuses this call's delta if it dequeues another command.
    }
}
void Rotation::skip() noexcept {
    if (!commands_.empty()) current_ = commands_.back().target;
    else if (running_) {
        current_ = end_;
        if (current_ < 0) current_ += turn;
        if (current_ >= turn) current_ -= turn;
    }
    commands_.clear();
    running_ = false;
}

WindRandom::WindRandom(std::uint32_t seed) : words_{123456789u, 362436069u, 521288629u, seed} {}
float WindRandom::next() noexcept {
    const auto t = words_[0] ^ (words_[0] << 11);
    const auto w = (t ^ (t >> 8)) ^ words_[3] ^ (words_[3] >> 19);
    words_ = {words_[1], words_[2], words_[3], w};
    const std::uint32_t bits = 0x3f800000u | (w & 0x007fffffu);
    float value;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(bits));
    return value - 1.f;
}
void Wind::start(float start, float goal, float speed, float low, float high, float model_scale) {
    for (float v : {start, goal, speed, low, high, model_scale}) require_finite(v);
    if (speed < 0) {
        std::swap(start, goal);
        speed = -speed;
    }
    if (start == goal || speed == 0 || (low == 0 && high == 0)) { stop(); return; }
    if (model_scale == 0) throw PsbError(PsbErrorCode::invalid, "zero E-mote wind model scale");
    const float next_start = start / model_scale, next_end = goal / model_scale;
    const float next_speed = speed / model_scale;
    require_finite(next_start); require_finite(next_end); require_finite(next_speed);
    require_finite(low - high);
    if (!active_ || start != input_start_ || goal != input_goal_) {
        pulses_ = {};
        input_start_ = start; input_goal_ = goal;
        start_ = next_start; goal_ = next_end;
    }
    speed_ = goal_ - start_ >= 0 ? next_speed : -next_speed;
    input_speed_ = speed;
    low_ = low; high_ = high; timer_ = 0;
    active_ = true;
}
void Wind::stop() noexcept {
    active_ = false;
    pulses_ = {};
}
void Wind::assign_configuration(const Wind& source, float model_scale) {
    // AssignState copies the five saved StartWind arguments before calling
    // StartWind. An existing target keeps its own pulse field and endpoints.
    input_start_ = source.input_start_;
    input_goal_ = source.input_goal_;
    input_speed_ = source.input_speed_;
    low_ = source.low_;
    high_ = source.high_;
    start(input_start_, input_goal_, input_speed_, low_, high_, model_scale);
}
void Wind::update(float frames, WindRandom& random) {
    timer_ += frames;
    while (timer_ >= 0) {
        timer_ -= 1.f;
        if (random.next() >= 0.0625f) continue;
        auto slot = std::find_if(pulses_.begin(), pulses_.end(), [](const Pulse& p){ return !p.live; });
        if (slot != pulses_.end()) *slot = {start_, high_ + (low_ - high_) * random.next(), true};
    }
    for (auto& pulse : pulses_) if (pulse.live) {
        pulse.center += speed_ * frames;
        if ((speed_ > 0 && pulse.center > goal_) || (speed_ < 0 && pulse.center < goal_))
            pulse.live = false;
    }
}
void Wind::advance(float frames, WindRandom& random) {
    require_finite(frames);
    if (frames < 0 || frames > 4096 * 1.1f) throw PsbError(PsbErrorCode::limit, "E-mote wind step budget exceeded");
    if (!active_) return;
    // Wind is visited from the base-control loop; it is already advanced
    // when the separate bust/pendulum evaluation samples knot coordinates.
    while (frames > 0) {
        const float step = std::min(frames, 1.1f);
        update(step, random);
        frames -= step;
    }
}
void Wind::advance(float frames) {
    if (!active_ || frames == 0) return;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    static WindRandom random(static_cast<std::uint32_t>(std::time(nullptr)));
    advance(frames, random);
}
float Wind::at(float position) const noexcept {
    if (active_) for (const auto& pulse : pulses_) if (pulse.live) {
        const float radius = (pulse.power * 0.5f) * 4.f;
        if (position > pulse.center - radius && position < pulse.center + radius)
            return speed_ >= 0 ? pulse.power : -pulse.power;
    }
    return 0;
}
PsbValue Rotation::state() const {
    auto s=state::object();
    s.object["current"]=state::number(current_);
    s.object["running"]=state::number(running_ ? 1 : 0);
    if (running_) s.object["tween"]=solver_state::pack<5>({begin_,end_,exponent_,progress_,rate_});
    auto queue=state::list();
    for (const auto& command:commands_) queue.array.push_back(
        solver_state::pack<3>({command.target,command.rate,command.exponent}));
    s.object["queue"]=std::move(queue);
    return s;
}
void Rotation::restore(const PsbValue& s) {
    using solver_state::require;
    Rotation next;
    next.current_=state::finite(state::field(s,"current"));
    require(next.current_>=0 && next.current_<turn);
    next.running_=state::integer(state::field(s,"running"),1)!=0;
    if (next.running_) {
        const auto a=solver_state::unpack<5>(state::field(s,"tween"));
        require(a[0]>=0 && a[0]<turn && std::abs(a[1]-a[0])<=half_turn+0x1p-20f);
        require(a[2]>0 && a[3]>=0 && a[3]<1 && a[4]>0);
        next.begin_=a[0];next.end_=a[1];next.exponent_=a[2];next.progress_=a[3];next.rate_=a[4];
    }
    const auto& q=state::field(s,"queue");
    require(q.kind==PsbValue::Kind::array && q.array.size()<=1024);
    for (const auto& row:q.array) {
        const auto a=solver_state::unpack<3>(row);
        require(a[0]>=0 && a[0]<turn && a[1]>0 && a[2]>0);
        next.commands_.push_back({a[0],a[1],a[2]});
    }
    *this=std::move(next);
}

PsbValue Wind::state() const {
    auto s=state::object();
    s.object["on"]=state::number(active_ ? 1 : 0);
    if (input_speed_ != 0)
        s.object["request"]=solver_state::pack<5>({input_start_,input_goal_,input_speed_,low_,high_});
    if (!active_) return s;
    s.object["field"]=solver_state::pack<8>({input_start_,input_goal_,start_,goal_,speed_,low_,high_,timer_});
    auto pulses=state::list();
    for(std::size_t i=0;i<pulses_.size();++i) if(pulses_[i].live) {
        const auto& p=pulses_[i];
        pulses.array.push_back(solver_state::pack<3>({static_cast<float>(i),p.center,p.power}));
    }
    s.object["pulses"]=std::move(pulses);
    return s;
}
void Wind::restore(const PsbValue& s, float model_scale) {
    using solver_state::require;
    Wind next;
    next.active_=state::integer(state::field(s,"on"),1)!=0;
    if (next.active_) {
        const auto a=solver_state::unpack<8>(state::field(s,"field"));
        require(a[0]!=a[1] && a[7]>=-1 && a[7]<=0);
        next.input_start_=a[0];next.input_goal_=a[1];next.start_=a[2];next.goal_=a[3];
        next.speed_=a[4];next.low_=a[5];next.high_=a[6];next.timer_=a[7];
        if (!s.find("request")) {
            next.input_speed_=std::abs(next.speed_ * model_scale);
            require_finite(next.input_speed_);
        }
        const auto& rows=state::field(s,"pulses");
        require(rows.kind==PsbValue::Kind::array && rows.array.size()<=next.pulses_.size());
        int prior=-1;
        for(const auto& row:rows.array) {
            const auto values=solver_state::unpack<3>(row);
            require(values[0]>=0 && values[0]<128 && std::trunc(values[0])==values[0]);
            const int slot=static_cast<int>(values[0]);
            require(slot>prior);prior=slot;
            next.pulses_[static_cast<std::size_t>(slot)]={values[1],values[2],true};
        }
    }
    if (const auto* request = s.find("request")) {
        const auto p = solver_state::unpack<5>(*request);
        require(p[0] != p[1] && p[2] > 0 && (p[3] != 0 || p[4] != 0));
        require(!next.active_ || (next.input_start_ == p[0] && next.input_goal_ == p[1] &&
                                  next.low_ == p[3] && next.high_ == p[4]));
        next.input_start_ = p[0]; next.input_goal_ = p[1]; next.input_speed_ = p[2];
        next.low_ = p[3]; next.high_ = p[4];
    }
    *this=next;
}
} // namespace serica::psb

