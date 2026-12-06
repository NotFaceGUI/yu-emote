// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/emote_transition.hpp"
#include "serica/psb_document.hpp"
#include <deque>
#include <functional>
#include <map>
#include <set>

namespace serica::psb {
using ScalarChannels = std::map<std::string, EmoteTransitionController, std::less<>>;

class MouthControls {
public:
    explicit MouthControls(const PsbValue* definitions = nullptr);
    void command(std::string_view name, const EmoteTransitionCommand& value, bool append);
    void process(float frames);
    void publish(std::map<std::string, float, std::less<>>& buffer) const;
    void skip();
    void assign_controls(const MouthControls& source);
    template<class TimelineOwns> bool animating(TimelineOwns owns) const {
        for (const auto& pair : pairs_)
            if ((pair.talk.state().state || pair.talk.queued_commands()) &&
                !owns(pair.form_name) && !owns(pair.talk_name)) return true;
        return false;
    }
    bool empty() const noexcept { return pairs_.empty(); }
    PsbValue state() const;
    void restore(const PsbValue& saved);
private:
    struct Pair {
        std::string form_name, talk_name;
        std::int32_t form;
        EmoteTransitionController talk;
    };
    std::vector<Pair> pairs_;
    std::map<std::string, std::size_t, std::less<>> by_name_;
};

class OrbitControls {
public:
    explicit OrbitControls(const PsbValue* definitions = nullptr);
    void advance(float frames, const std::function<void(const std::string&,float,float)>& write);
    bool empty() const noexcept { return items_.empty(); }
    PsbValue state() const;
    void restore(const PsbValue& state);
private:
    struct Orbit {
        std::string label;
        float interval = 0, phase = 0;
        bool first = true, tween = false;
        std::vector<float> frames;
    };
    std::vector<Orbit> items_;
};

class SelectorControls {
public:
    void initialize(const PsbValue* list, const std::set<std::string, std::less<>>& transitions,
                    ScalarChannels& channels);
    bool owns(std::string_view option) const { return owned_.count(option) != 0; }
    bool animating(std::string_view label) const;
    void command(std::string_view label, float value, float duration, float exponent,
                 bool append, ScalarChannels& channels);
    void process(float frames, ScalarChannels& channels);
    void skip(ScalarChannels& channels);
    void assign_controls(const SelectorControls& source);
    bool empty() const noexcept { return selectors_.empty(); }
    PsbValue state() const;
    void restore(const PsbValue& state);
private:
    struct Command { int value; float duration, exponent; };
    struct Playback {
        int value = 0;
        float rate = 0, phase = 0;
        bool running = false;
        std::deque<Command> pending;
    };
    struct Option { std::string receiver; float off, on; };
    struct Selector {
        std::string label;
        std::vector<Option> options;
        Playback playback;
        void select(int value, float duration, float exponent, ScalarChannels& channels);
    };
    std::vector<Selector> selectors_;
    std::map<std::string,std::size_t,std::less<>> by_name_;
    std::set<std::string,std::less<>> owned_;
};
}
