#include "psb_grid_cache.hpp"
// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/psb_player.hpp"
#include "serica/emote_apilog.hpp"
#include "serica/emote_player.hpp"
#include "serica/emote_transition.hpp"
#include "serica/psb_frame_renderer.hpp"
#include "emote_easing.hpp"
#include "psb_frame_signature.hpp"
#include "psb_apilog.hpp"
#include "psb_physics.hpp"
#include "psb_wind.hpp"
#include "psb_blink.hpp"
#include "psb_controls.hpp"
#include "psb_graph_control.hpp"
#include "psb_state.hpp"
#include "psb_stereovision.hpp"
#include "psb_player_metadata.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <utility>

namespace serica {
namespace {
using Method = EmoteMethod;

bool same_pose(const psb::Pose& a, const psb::Pose& b) noexcept {
    return a.variables == b.variables && a.x == b.x && a.y == b.y &&
        a.scale == b.scale && a.mesh_ratio == b.mesh_ratio && a.rot == b.rot &&
        a.grayscale == b.grayscale && a.color == b.color && a.smoothing == b.smoothing;
}
constexpr std::array methods{Method::playTimeline,
    Method::fadeInTimeline,
    Method::fadeOutTimeline,
    Method::isTimelinePlaying,
    Method::stopTimeline,
    Method::setVariable,
    Method::getVariable,
    Method::progress,
    Method::step,
    Method::skip,
    Method::pass,
    Method::setScale,
    Method::setCoord,
    Method::setColor,
    Method::setMeshDivisionRatio,
    Method::setHairScale,
    Method::setBustScale,
    Method::isAnimating,
    Method::setTimelineBlendRatio,
    Method::getTimelineBlendRatio,
    Method::isLoopTimeline,
    Method::getTimelineTotalFrameCount,
    Method::countMainTimelines,
    Method::getMainTimelineLabelAt,
    Method::countDiffTimelines,
    Method::getDiffTimelineLabelAt,
    Method::countPlayingTimelines,
    Method::getPlayingTimelineLabelAt,
    Method::getPlayingTimelineFlagsAt,
    Method::addUserDefinedVariable,
    Method::setVariableDiff,
    Method::getVariableDiff,
    Method::countVariables,
    Method::getVariableLabelAt,
    Method::countVariableFrameAt,
    Method::getVariableFrameLabelAt,
    Method::getVariableFrameValueAt,
    Method::getState,
    Method::assignState,
    Method::clone,
    Method::show,
    Method::hide,
    Method::isHidden,
    Method::getCoord,
    Method::getScale,
    Method::setRot,
    Method::getRot,
    Method::getColor,
    Method::setGrayscale,
    Method::getGrayscale,
    Method::getMeshDivisionRatio,
    Method::getHairScale,
    Method::getBustScale,
    Method::setPartsScale,
    Method::getPartsScale,
    Method::setSmoothing,
    Method::getSmoothing,
    Method::setQueuing,
    Method::getQueuing,
    Method::setBlinkEnabled,
    Method::getBlinkEnabled,
    Method::setAsOriginalScale,
    Method::isAsOriginalScale,
    Method::getSuitableClearColor,
    Method::isCharaProfileAvailable,
    Method::getCharaHeight,
    Method::countCharaProfiles,
    Method::getCharaProfileLabelAt,
    Method::getCharaProfile,
    Method::startWind,
    Method::stopWind,
    Method::setOuterForce,
    Method::getOuterForce,
    Method::setOuterRot,
    Method::getOuterRot,
    Method::startRecordAPILog,
    Method::stopRecordAPILog,
    Method::isRecordingAPILog,
    Method::startReplayAPILog,
    Method::stopReplayAPILog,
    Method::isReplayingAPILog,
    Method::clearAPILog,
    Method::getAPILog,
    Method::setAPILog,
    Method::initCore,
    Method::addRef,
    Method::release,
    Method::refCount,
    Method::getStereovisionEnabled,
    Method::getStereovisionVolume,
    Method::getStereovisionParallaxRatio,
    Method::getStereovisionRenderScreen,
    Method::setStereovisionEnabled,
    Method::setStereovisionVolume,
    Method::setStereovisionParallaxRatio,
    Method::setStereovisionRenderScreen,
    Method::isModified,
    Method::render};
bool has_method(Method m) noexcept {
    return std::find(methods.begin(), methods.end(), m) != methods.end();
}
// Zen2Han @79e944 normalizes U+FF01..U+FF5E to printable ASCII.
std::string timeline_key(std::string_view name) {
    std::string out;
    for (std::size_t i = 0; i < name.size();) {
        if (i + 2 < name.size() && static_cast<unsigned char>(name[i]) == 0xef) {
            const auto mid = static_cast<unsigned char>(name[i + 1]);
            const auto low = static_cast<unsigned char>(name[i + 2]);
            if ((mid == 0xbc && low >= 0x81 && low <= 0xbf) ||
                (mid == 0xbd && low >= 0x80 && low <= 0x9e)) {
                out.push_back(static_cast<char>((mid == 0xbc ? 0 : 64) + (low & 63) + 32));
                i += 3;
                continue;
            }
        }
        out.push_back(name[i++]);
    }
    return out;
}
using Controller = EmoteTransitionController;
using Values = std::array<float, 4>;
using ChannelMap = std::map<std::string, Controller, std::less<>>;
using VariableNames = std::set<std::string, std::less<>>;

enum class VariableRoute { physics, eye, brow, transition, mouth, mouth_talk, selector, immediate };
using VariableRoutes = std::map<std::string, VariableRoute, std::less<>>;

void register_controls(const PsbValue& metadata, std::string_view group, VariableRoute route,
                       VariableRoutes& routes) {
    const auto* list = metadata.find(group);
    if (!list || list->kind == PsbValue::Kind::null) return;
    if (list->kind != PsbValue::Kind::array)
        throw PsbError(PsbErrorCode::invalid, "invalid E-mote control list");
    for (const auto& row : list->array) {
        if (row.kind != PsbValue::Kind::object)
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote control entry");
        const auto* enabled = row.find("enabled");
        if (!enabled || enabled->kind == PsbValue::Kind::null) continue;
        if (enabled->kind != PsbValue::Kind::boolean && enabled->kind != PsbValue::Kind::integer)
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote control flag");
        if (!(enabled->kind == PsbValue::Kind::boolean ? enabled->boolean : enabled->integer != 0)) continue;
        auto claim = [&](const PsbValue* label, VariableRoute kind) {
            if (!label || label->kind != PsbValue::Kind::string || label->string.empty() ||
                label->string.size() > 4096 || label->string.find('\0') != std::string::npos)
                throw PsbError(PsbErrorCode::invalid, "invalid E-mote control variable name");
            routes.emplace(label->string, kind);
        };
        if (route == VariableRoute::physics) {
            for (const auto* key : {"var_lr", "var_ud", "var_lrm"}) {
                const auto* field = row.find(key);
                if (field && field->kind == PsbValue::Kind::string && !field->string.empty())
                    claim(field, route);
            }
            continue;
        }
        claim(row.find("label"), route);
        if (group == "mouthControl") {
            const auto* talk = row.find("talkLabel");
            if (talk && talk->kind != PsbValue::Kind::null &&
                !(talk->kind == PsbValue::Kind::string && talk->string.empty()))
                claim(talk, VariableRoute::mouth_talk);
        }
    }
}

VariableRoutes variable_routes(const PsbValue& metadata, VariableNames& instant) {
    VariableRoutes routes;
    for (const auto* group : {"bustControl", "hairControl", "partsControl"})
        register_controls(metadata, group, VariableRoute::physics, routes);
    register_controls(metadata, "eyeControl", VariableRoute::eye, routes);
    register_controls(metadata, "eyebrowControl", VariableRoute::brow, routes);
    register_controls(metadata, "mouthControl", VariableRoute::mouth, routes);
    register_controls(metadata, "transitionControl", VariableRoute::transition, routes);
    register_controls(metadata, "selectorControl", VariableRoute::selector, routes);
    if (metadata.find("immediateControl")) {
        register_controls(metadata, "immediateControl", VariableRoute::immediate, routes);
    } else {
        for (const auto* label : {"face_cheek", "face_tears", "face_eye_hi"})
            if (routes.emplace(label, VariableRoute::immediate).second) instant.emplace(label);
    }
    return routes;
}

float finite(float v) {
    if (!std::isfinite(v))
        throw std::invalid_argument("E-mote requires finite playback inputs");
    return v;
}
Controller channel(unsigned dimension, Values values = {}) {
    EmoteTransitionState s;
    s.dimension = dimension;
    s.current = values;
    return Controller(s, [](float base, float power) { return std::pow(base, power); });
}
EmoteTransitionCommand eased_command(Values value, float duration, float easing) {
    finite(easing);
    return {value, duration, duration > 0 ? detail::controller_exponent(easing) : 1.0f};
}
void set(Controller& c, Values value, float duration, float easing, bool queuing = false) {
    c.set_command(eased_command(value, duration, easing), queuing);
}
void tick(Controller& c, float delta) {
    Values v{};
    c.process(delta, v.data(), v.size());
}

struct Playing {
    const PsbTimeline* def = nullptr;
    std::optional<EmoteForwardTimeline> forward;
    std::vector<std::string> channels;
    ChannelMap offsets;
    Controller weight = channel(1, {1});
    float end = 0;
    bool differential = false, fading_out = false, passed = false, loop_cued = false;
    bool skip_instant = false;
    unsigned flags() const noexcept {
        return (differential ? 2u : 0u) | ((skip_instant || passed) ? 4u : 0u);
    }
};
using Plays = std::vector<Playing>;
// Playback clocks and authored loop endpoints are consumed as binary32.
// A nonpositive span cannot advance the cursor on a wrap. Play it once.
bool loops(const PsbTimeline& timeline) noexcept {
    const auto begin = static_cast<float>(timeline.loop_begin);
    return begin >= 0 && static_cast<float>(timeline.loop_end) > begin;
}
class Player final : public EmotePlayer {
public:
    explicit Player(std::shared_ptr<const PsbModel> m, std::shared_ptr<PsbFrameRenderer> renderer)
        : model(std::move(m)), renderer_(std::move(renderer)) {
        if (!model)
            throw std::invalid_argument("E-mote requires a decoded model");
        const auto& primary = model->primary_archive();
        physics.emplace(primary.metadata);
        metadata.emplace(primary);
        eyes=psb::BlinkControls(primary.metadata);
        routes = variable_routes(primary.metadata, instant);
        if (const auto* list = primary.metadata.find("variableList"))
            for (const auto& item : list->array)
                if (const auto* name = item.find("label"); name && name->kind == PsbValue::Kind::string)
                    variables.emplace(name->string, channel(1));
        if (const auto* list = primary.metadata.find("instantVariableList"))
            for (const auto& v : list->array)
                if (v.kind == PsbValue::Kind::string)
                    instant.insert(v.string);
        for (const auto& t : primary.timelines) {
            if (!timelines.emplace(timeline_key(t.label), &t).second)
                throw PsbError(PsbErrorCode::unsupported, "ambiguous normalized PSB timeline label");
            for (const auto& v : t.variables)
                if (variables.find(v.label) == variables.end())
                    variables.emplace(v.label, channel(1));
        }
        std::set<std::string,std::less<>> transitions;
        for (const auto& [name,route] : routes) {
            if (route == VariableRoute::transition) transitions.insert(name);
            if (route != VariableRoute::immediate && route != VariableRoute::physics && !variables.count(name))
                variables.emplace(name, channel(1));
        }
        for (const auto& [group, kind] : {std::make_pair("eyeControl",VariableRoute::eye),
                                         std::make_pair("eyebrowControl",VariableRoute::brow)}) {
            if (const auto* list = primary.metadata.find(group))
                for (const auto& row : list->array) {
                    const auto* enabled = row.find("enabled");
                    if (!enabled || !(enabled->kind == PsbValue::Kind::boolean ? enabled->boolean : enabled->integer)) continue;
                    const auto& name = psb::state::field(row,"label").string;
                    if (routes.at(name) != kind) continue;
                    const auto [it, inserted] = graph_controls_.try_emplace(name,row);
                    if (inserted) set(variables.at(name),{it->second.initial()},0,0);
                }
        }
        mouths_ = psb::MouthControls(primary.metadata.find("mouthControl"));
        selectors_.initialize(primary.metadata.find("selectorControl"),transitions,variables);
        orbits_ = psb::OrbitControls(primary.metadata.find("orbitControl"));
        refresh_variable_buffer();
        buffered_pose_ = current_pose();
        stereovision_.emplace(*model, buffered_pose_);
        motion_frame_.evaluate(*model, buffered_pose_, nullptr, true);
    }
    Player(const Player& other)
        : EmotePlayer(), model(other.model), renderer_(other.renderer_), timelines(other.timelines), instant(other.instant),
          routes(other.routes), user_transitions_(other.user_transitions_),
          variables(other.variables), variable_buffer_(other.variable_buffer_), graph_controls_(other.graph_controls_), selectors_(other.selectors_),
          mouths_(other.mouths_), orbits_(other.orbits_), active(other.active), metadata(other.metadata),
          differences(other.differences), rot(other.rot), outer_rot(other.outer_rot),
          grayscale(other.grayscale), parts_scale(other.parts_scale), hidden(other.hidden),
          smoothing(other.smoothing), queuing(other.queuing), as_original_scale(other.as_original_scale),
          controllers_dirty_(other.controllers_dirty_),
          physics(other.physics), displayed_variables(other.displayed_variables), eyes(other.eyes),
          coord(other.coord), scale(other.scale), color(other.color),
          mesh_ratio(other.mesh_ratio), hair_scale(other.hair_scale), bust_scale(other.bust_scale),
          stereovision_(other.stereovision_), buffered_pose_(other.buffered_pose_),
          second_eye_(other.second_eye_), buffered_hidden_(other.buffered_hidden_),
          visibility_changed_(other.visibility_changed_) {
        stereovision_->assign(stereovision_->settings());
        motion_frame_.evaluate(*model, buffered_pose_, nullptr, true);
    }
    bool supports(Method m) const noexcept override {
        if (m == Method::render) return renderer_ && renderer_->supports_current_target();
        return has_method(m);
    }
    bool has_frame_renderer() const noexcept { return bool(renderer_); }
    bool supports_description() const noexcept override { return true; }
    std::string describe() const override { return "E-mote Player"; }
    std::uint32_t addRef() override {
        if (references_ == std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("E-mote Player reference count exhausted");
        return ++references_;
    }
    std::uint32_t refCount() const override { return references_; }
    std::uint32_t release() override {
        if (!references_) return 0;
        const auto count = --references_;
        if (!count) {
            const auto retired = retire_owned_player();
            return 0;
        }
        return count;
    }
    void startRecordAPILog() override { api_log.start_record(); }
    void stopRecordAPILog() override { api_log.stop_record(); }
    bool isRecordingAPILog() const override { return api_log.is_recording(); }
    void startReplayAPILog() override { api_log.start_replay(); }
    void stopReplayAPILog() override { api_log.stop_replay(); }
    bool isReplayingAPILog() const override { return api_log.is_replaying(); }
    void clearAPILog() override { api_log.clear(); }
    std::optional<std::string> getAPILog() const override { return api_log.get(); }
    void setAPILog(const char* text) override { api_log.set(text); }
    void initCore() override {
        // Rev3294 PEmotePlayer::InitCore creates a fresh model core from
        // the retained resource archive. Keep the existing Proxy's owner.
        Player fresh(model, renderer_);
        api_log.clear();
        api_log.set_replay_delta(fresh.api_log.replay_delta());
        swap_animation_state(fresh);
        swap_evaluated_frame(fresh);
    }
    PsbValue capture_state() const {
        using namespace psb::state;
        auto out=object();auto& o=out.object;
        o["version"]=number(1);
        const auto controls=[&](const ChannelMap& controls) {
            auto map=object();for(const auto& c:controls)map.object[c.first]=psb::transition_state(c.second);return map;
        };
        o["variables"]=controls(variables);
        if (!user_transitions_.empty()) {
            auto names = list();
            for (const auto& name : user_transitions_) names.array.push_back(text(name));
            o["user_transitions"] = std::move(names);
        }
        auto buffer=object();
        for (const auto& [name, sample] : variable_buffer_) buffer.object[name] = number(sample);
        o["variable_buffer"]=std::move(buffer);
        if (!graph_controls_.empty()) {
            auto graphs = object();
            for (const auto& [name, control] : graph_controls_) graphs.object.emplace(name,control.state());
            o["graphs"] = std::move(graphs);
        }
        if (!selectors_.empty()) o["selectors"] = selectors_.state();
        if (!mouths_.empty()) o["mouths"] = mouths_.state();
        // An empty list can have been assigned to a model with authored orbits.
        if (!orbits_.empty() || model->primary_archive().metadata.find("orbitControl")) o["orbits"] = orbits_.state();
        auto diffs=list();
        for(const auto& d:differences){auto row=object();row.object["module"]=text(d.first.first);row.object["name"]=text(d.first.second);row.object["channel"]=psb::transition_state(d.second);diffs.array.push_back(std::move(row));}
        o["differences"]=std::move(diffs);
        for(const auto& item:std::initializer_list<std::pair<const char*,const Controller*>>{{"coord",&coord},{"scale",&scale},{"color",&color},{"grayscale",&grayscale}})
            o[item.first]=psb::transition_state(*item.second);
        o["rot"]=rot.state();o["outer_rot"]=outer_rot.state();o["physics"]=physics->state();o["eyes"]=eyes.state();
        // Version 1 readers cap the original map at 4096 entries. Only an
        // extended pose needs separate storage for its non-buffered channels.
        auto display = object();
        auto offsets = object();
        const bool extended = displayed_variables.size() > 4096;
        for (const auto& [name, value] : displayed_variables) {
            auto& samples = extended && !variable_buffer_.count(name) ? offsets : display;
            samples.object.emplace(name, number(value));
        }
        o["displayed_physics"] = std::move(display);
        if (!offsets.object.empty()) o["displayed_offsets"] = std::move(offsets);
        o["mesh"]=number(mesh_ratio);o["hair"]=number(hair_scale);o["bust"]=number(bust_scale);o["parts"]=number(parts_scale);
        o["hidden"]=number(hidden);o["smoothing"]=number(smoothing);o["queuing"]=number(queuing);o["original"]=number(as_original_scale);
        if (controllers_dirty_) o["controls_dirty"] = number(1);
        const auto& stereo = stereovision_->settings();
        auto stereo_state = list();
        stereo_state.array = {number(stereo.enabled), number(stereo.volume), number(stereo.parallax), number(stereo.screen)};
        o["stereovision"] = std::move(stereo_state);
        auto playing=list();
        for(const auto& t:active) {
            auto row=object();auto& r=row.object;
            r["label"]=text(t.def->label);r["differential"]=number(t.differential);r["fading"]=number(t.fading_out);r["passed"]=number(t.passed);r["loop_cued"]=number(t.loop_cued);
            if (t.skip_instant) r["skip_instant"] = number(1);
            r["weight"]=psb::transition_state(t.weight);r["offsets"]=controls(t.offsets);
            r["frame"]=number(t.forward->current_frame());auto cursors=list();for(const auto& track:t.forward->tracks())cursors.array.push_back(number(track.cursor));
            r["cursors"]=std::move(cursors);playing.array.push_back(std::move(row));
        }
        o["active"]=std::move(playing);return out;
    }
    void restore_state(const PsbValue& state) {
        using namespace psb::state;
        if(integer(field(state,"version"),1)!=1)throw std::invalid_argument("unsupported PSB Player state version");
        Player staged(model, renderer_);
        const auto controls=[](const PsbValue& value) {
            if(value.kind!=PsbValue::Kind::object || value.object.size()>4096)throw std::invalid_argument("invalid PSB state controller table");
            ChannelMap result;
            for(const auto& row:value.object) {
                const auto name=checked_name(row.first.c_str());
                if(name.size()!=row.first.size())throw std::invalid_argument("saved channel contains embedded NUL");
                auto c=psb::transition_from_state(row.second);
                if(c.state().dimension!=1)throw std::invalid_argument("saved scalar channel has wrong dimension");
                result.emplace(name,std::move(c));
            }
            return result;
        };
        const auto& playing=field(state,"active");
        if(playing.kind!=PsbValue::Kind::array || playing.array.size()>1024)throw std::invalid_argument("invalid PSB active state");
        for(const auto& row:playing.array) {
            const auto& label=field(row,"label");if(label.kind!=PsbValue::Kind::string)throw std::invalid_argument("invalid saved timeline label");
            const auto def=staged.timelines.find(timeline_key(label.string));if(def==staged.timelines.end() || def->second->label!=label.string)throw std::invalid_argument("saved timeline absent from model");
            if(std::any_of(staged.active.begin(),staged.active.end(),[&](const Playing& t){return t.def==def->second;}))
                throw std::invalid_argument("duplicate saved active timeline");
            Playing t;t.def=def->second;t.differential=flag(field(row,"differential"));t.fading_out=flag(field(row,"fading"));t.passed=flag(field(row,"passed"));t.loop_cued=flag(field(row,"loop_cued"));
            if (const auto* value = row.find("skip_instant")) t.skip_instant = flag(*value);
            const auto frame=psb::state::finite(field(row,"frame"));
            const bool loop=loops(*t.def);
            if(frame<0 || (t.loop_cued && !loop) || (t.passed && (loop || !t.differential)))
                throw std::invalid_argument("invalid saved timeline flags or clock");
            staged.cue(t,frame);
            auto tracks=t.forward->tracks();const auto& cursors=field(row,"cursors");
            if(cursors.kind!=PsbValue::Kind::array||cursors.array.size()!=tracks.size())throw std::invalid_argument("saved timeline track mismatch");
            for(std::size_t j=0;j<tracks.size();++j) {
                const auto cursor = integer(cursors.array[j],tracks[j].logical_count-1);
                // Pass freezes instant tracks at the point the command was issued.
                if (t.passed && tracks[j].flag) tracks[j].cursor = cursor;
                else if(cursor!=tracks[j].cursor)
                    throw std::invalid_argument("saved timeline cursor disagrees with its frame");
            }
            t.forward.emplace(std::move(tracks),t.flags(),frame);
            t.weight=psb::transition_from_state(field(row,"weight"));
            if(t.weight.state().dimension!=1)throw std::invalid_argument("saved weight has wrong dimension");
            auto offsets=controls(field(row,"offsets"));
            if(offsets.size()!=t.offsets.size())throw std::invalid_argument("saved timeline offsets do not match model");
            for(const auto& offset:t.offsets)if(!offsets.count(offset.first))throw std::invalid_argument("missing saved timeline offset");
            t.offsets=std::move(offsets);
            staged.active.push_back(std::move(t));
        }
        auto saved_variables=controls(field(state,"variables"));
        const auto& saved_buffer = field(state,"variable_buffer");
        if (const auto* names = state.find("user_transitions")) {
            if (names->kind != PsbValue::Kind::array || names->array.size() > saved_variables.size())
                throw std::invalid_argument("invalid saved user transitions");
            for (const auto& item : names->array) {
                if (item.kind != PsbValue::Kind::string || !saved_variables.count(item.string)
                        || staged.routes.count(item.string) || staged.instant.count(item.string)
                        || !staged.user_transitions_.insert(item.string).second)
                    throw std::invalid_argument("invalid saved user transition");
            }
        }
        for (const auto& [name, initial] : staged.variables)
            if (!saved_variables.count(name)) throw std::invalid_argument("saved state omits a model variable");
        if (saved_variables.size() > 4096) throw std::length_error("PSB variable budget exceeded");
        staged.variables=std::move(saved_variables);
        if (const auto* graphs = state.find("graphs")) {
            if (graphs->kind != PsbValue::Kind::object || graphs->object.size() != staged.graph_controls_.size())
                throw std::invalid_argument("saved expression graph controller layout mismatch");
            for (auto& [name,control] : staged.graph_controls_) control.restore(field(*graphs,name));
        }
        if (const auto* selectors = state.find("selectors")) staged.selectors_.restore(*selectors);
        if (!staged.mouths_.empty() || state.find("mouths")) staged.mouths_.restore(field(state,"mouths"));
        if (const auto* orbits = state.find("orbits")) staged.orbits_.restore(*orbits);
        const auto& diffs=field(state,"differences");if(diffs.kind!=PsbValue::Kind::array||diffs.array.size()>4096)throw std::invalid_argument("invalid saved module differences");
        for(const auto& row:diffs.array) {
            const auto& module=field(row,"module");const auto& name=field(row,"name");
            if(module.kind!=PsbValue::Kind::string||name.kind!=PsbValue::Kind::string)throw std::invalid_argument("invalid saved module name");
            auto c=psb::transition_from_state(field(row,"channel"));
            if(c.state().dimension!=1 || checked_name(module.string.c_str()).size()!=module.string.size()
                || checked_name(name.string.c_str()).size()!=name.string.size())throw std::invalid_argument("invalid saved difference channel");
            if(!staged.differences.emplace(std::make_pair(module.string,name.string),std::move(c)).second)
                throw std::invalid_argument("duplicate saved difference channel");
        }
        staged.coord=psb::transition_from_state(field(state,"coord"));staged.scale=psb::transition_from_state(field(state,"scale"));staged.color=psb::transition_from_state(field(state,"color"));staged.grayscale=psb::transition_from_state(field(state,"grayscale"));
        if(staged.coord.state().dimension!=2 || staged.scale.state().dimension!=1
            || staged.color.state().dimension!=4 || staged.grayscale.state().dimension!=1)
            throw std::invalid_argument("saved transform channel has wrong dimension");
        staged.rot.restore(field(state,"rot"));staged.outer_rot.restore(field(state,"outer_rot"));
        staged.physics->restore(field(state,"physics"));staged.eyes.restore(field(state,"eyes"));
        staged.variable_buffer_.clear();
        if (saved_buffer.kind != PsbValue::Kind::object || saved_buffer.object.size() > 4096)
            throw std::invalid_argument("invalid saved logical variable buffer");
        for (const auto& [key, sample] : saved_buffer.object) {
            if (checked_name(key.c_str()).size() != key.size())
                throw std::invalid_argument("invalid saved logical variable name");
            staged.variable_buffer_.emplace(key, psb::state::finite(sample));
        }
        const auto& display=field(state,"displayed_physics");if(display.kind!=PsbValue::Kind::object||display.object.size()>4096)throw std::invalid_argument("invalid published physical state");
        for (const auto& row : display.object) {
            auto name = checked_name(row.first.c_str());
            if (name.size() != row.first.size())
                throw std::invalid_argument("invalid saved published physical name");
            staged.displayed_variables.emplace(std::move(name), psb::state::finite(row.second));
        }
        if (const auto* offsets = state.find("displayed_offsets")) {
            if (offsets->kind != PsbValue::Kind::object)
                throw std::invalid_argument("invalid published offset state");
            const auto declared = staged.current_pose();
            if (offsets->object.size() > declared.variables.size())
                throw std::invalid_argument("too many published offsets");
            for (const auto& [name, sample] : offsets->object) {
                if (staged.variable_buffer_.count(name) || !declared.variables.count(name) ||
                    checked_name(name.c_str()).size() != name.size() ||
                    !staged.displayed_variables.emplace(name, psb::state::finite(sample)).second)
                    throw std::invalid_argument("invalid published offset channel");
            }
        }
        staged.mesh_ratio=psb::state::finite(field(state,"mesh"));staged.hair_scale=psb::state::finite(field(state,"hair"));staged.bust_scale=psb::state::finite(field(state,"bust"));staged.parts_scale=psb::state::finite(field(state,"parts"));
        if(staged.mesh_ratio<0)throw std::invalid_argument("negative saved mesh ratio");
        staged.hidden=flag(field(state,"hidden"));staged.smoothing=flag(field(state,"smoothing"));staged.queuing=flag(field(state,"queuing"));staged.as_original_scale=flag(field(state,"original"));
        const auto* dirty = state.find("controls_dirty");
        staged.controllers_dirty_ = dirty && flag(*dirty);
        if (const auto* stereo = state.find("stereovision")) {
            if (stereo->kind != PsbValue::Kind::array || stereo->array.size() != 4)
                throw std::invalid_argument("invalid PSB stereovision state");
            staged.stereovision_->assign({flag(stereo->array[0]), psb::state::finite(stereo->array[1]),
                psb::state::finite(stereo->array[2]), integer(stereo->array[3])});
        }
        auto pose = staged.display_pose();
        staged.buffer_frame(std::move(pose), true);
        swap_animation_state(staged);
        swap_evaluated_frame(staged);
    }
    void addUserDefinedVariable(const char* name) override {
        const auto key = checked_name(name);
        if (routes.count(key) || instant.count(key) || user_transitions_.count(key)) return;
        if (!variables.count(key) && variables.size() >= 4096) throw std::length_error("PSB variable budget exceeded");
        auto initial = channel(1);
        const auto registration = user_transitions_.insert(key).first;
        try {
            variables.insert_or_assign(key, std::move(initial));
        } catch (...) {
            user_transitions_.erase(registration);
            throw;
        }
        controllers_dirty_ = true;
    }
    void setVariableDiff(const char* module, const char* name, float value, float duration, float easing) override {
        const auto key = std::make_pair(checked_name(module), checked_name(name));
        const auto call = trace_api("SetVariableDiff", module, name, value, duration, easing);
        const auto command = eased_command({value}, duration, easing);
        auto it = differences.find(key);
        if (it == differences.end()) {
            if (differences.size() >= 4096) throw std::length_error("PSB difference budget exceeded");
            it = differences.emplace(key, channel(1)).first;
        }
        it->second.set_command(command, queuing);
    }
    float getVariableDiff(const char* module, const char* name) const override {
        const auto it = differences.find({checked_name(module), checked_name(name)});
        return it == differences.end() ? 0.f : it->second.state().current[0];
    }
    std::uint32_t countVariables() const override { return metadata->countVariables(); }
    std::optional<std::string> getVariableLabelAt(std::uint32_t i) const override { return metadata->getVariableLabelAt(i); }
    std::uint32_t countVariableFrameAt(std::uint32_t i) const override { return metadata->countVariableFrameAt(i); }
    std::optional<std::string> getVariableFrameLabelAt(std::uint32_t i,std::uint32_t j) const override { return metadata->getVariableFrameLabelAt(i,j); }
    float getVariableFrameValueAt(std::uint32_t i,std::uint32_t j) const override { return metadata->getVariableFrameValueAt(i,j); }
    std::uint32_t countMainTimelines() const override { return metadata->countMainTimelines(); }
    std::uint32_t countDiffTimelines() const override { return metadata->countDiffTimelines(); }
    std::optional<std::string> getMainTimelineLabelAt(std::uint32_t i) const override { return metadata->getMainTimelineLabelAt(i); }
    std::optional<std::string> getDiffTimelineLabelAt(std::uint32_t i) const override { return metadata->getDiffTimelineLabelAt(i); }
    std::uint32_t getSuitableClearColor() const override { return metadata->getSuitableClearColor(); }
    bool isCharaProfileAvailable() const override { return metadata->isCharaProfileAvailable(); }
    float getCharaHeight() const override { return metadata->getCharaHeight(); }
    std::uint32_t countCharaProfiles() const override { return metadata->countCharaProfiles(); }
    std::optional<std::string> getCharaProfileLabelAt(std::uint32_t i) const override { return metadata->getCharaProfileLabelAt(i); }
    float getCharaProfile(const char* key) const override { return metadata->getCharaProfile(key,as_original_scale); }
    std::uint32_t countPlayingTimelines() const override { return static_cast<std::uint32_t>(active.size()); }
    std::optional<std::string> getPlayingTimelineLabelAt(std::uint32_t i) const override { return i<active.size()?active[i].def->label:std::string{}; }
    std::uint32_t getPlayingTimelineFlagsAt(std::uint32_t i) const override { return i<active.size()?1u|active[i].flags():0u; }
    bool isLoopTimeline(const char* name) const override {
        const auto it=timelines.find(timeline_key(checked_name(name)));
        return it!=timelines.end() && loops(*it->second);
    }
    float getTimelineTotalFrameCount(const char* name) const override {
        const auto it=timelines.find(timeline_key(checked_name(name)));
        if(it==timelines.end() || loops(*it->second)) return 0;
        float end=std::max(0.f,float(it->second->last_time));
        if(it->second->last_time<0) for(const auto& track:it->second->variables)
            if(!track.frames.empty()) end=std::max(end,float(track.frames.back().time));
        return end;
    }
    void setTimelineBlendRatio(const char* name,float ratio,float duration,float easing,bool stop) override {
        finite(ratio);finite(duration);finite(easing);
        auto it=find(name);
        const auto call = trace_api("SetTimelineBlendRatio", name, ratio, duration, easing, int(stop));
        if(it==active.end())return;
        set(it->weight,{ratio},duration,easing,queuing);
        it->fading_out=stop;
    }
    float getTimelineBlendRatio(const char* name) const override {
        const auto key=timeline_key(checked_name(name));
        for(const auto& entry:active)if(timeline_key(entry.def->label)==key)return entry.weight.state().current[0];
        return 0;
    }
    void show() override {
        visibility_changed_ = visibility_changed_ || hidden;
        hidden = false;
    }
    void hide() override {
        visibility_changed_ = visibility_changed_ || !hidden;
        hidden = true;
    }
    bool isHidden() const override { return hidden; }
    bool getStereovisionEnabled() const override { return stereovision_->settings().enabled; }
    float getStereovisionVolume() const override { return stereovision_->settings().volume; }
    float getStereovisionParallaxRatio() const override { return stereovision_->settings().parallax; }
    std::uint32_t getStereovisionRenderScreen() const override { return stereovision_->settings().screen; }
    void setStereovisionEnabled(bool enabled) override { stereovision_->set_enabled(enabled); }
    void setStereovisionVolume(float volume) override { stereovision_->set_volume(finite(volume)); }
    void setStereovisionParallaxRatio(float ratio) override { stereovision_->set_parallax(finite(ratio)); }
    void setStereovisionRenderScreen(std::uint32_t screen) override { stereovision_->set_screen(screen); }
    bool isModified() const override { return motion_frame_.modified(); }
    void render() override {
        if (!supports(Method::render))
            throw std::logic_error("E-mote renderer has no current color target");
        if (!buffered_hidden_) renderer_->render_current(model, selected_buffer());
    }
    void getCoord(float& x,float& y) const override { x=coord.state().current[0];y=coord.state().current[1]; }
    float getScale() const override { return scale.state().current[0]; }
    float getRot() const override { return rot.get(); }
    void setRot(float v,float duration,float easing) override {
        const auto call = trace_api("SetRot", v, duration, easing);
        rot.set(finite(v),duration,easing,queuing);
        controllers_dirty_ = true;
    }
    float getGrayscale() const override { return std::floor(std::clamp(grayscale.state().current[0],0.f,1.f)*255.f)/255.f; }
    void setGrayscale(float v,float duration,float easing) override {
        const auto call = trace_api("SetGrayscale", v, duration, easing);
        set(grayscale,{finite(v)},duration,easing,queuing);
        controllers_dirty_ = true;
    }
    std::uint32_t getColor() const override {
        std::uint32_t result=0;for(float v:color.state().current)
            result=(result<<8)|static_cast<unsigned>(std::clamp(v,0.f,255.f));
        return result;
    }
    float getMeshDivisionRatio() const override { return mesh_ratio; }
    float getHairScale() const override { return hair_scale; }
    float getBustScale() const override { return bust_scale; }
    float getPartsScale() const override { return parts_scale; }
    void setPartsScale(float v) override { parts_scale=finite(v); }
    bool getSmoothing() const override { return smoothing; }
    void setSmoothing(bool v) override { smoothing=v; }
    bool getQueuing() const override { return queuing; }
    void setQueuing(bool v) override { queuing=v; }
    bool getBlinkEnabled() const override { return eyes.enabled(); }
    void setBlinkEnabled(bool v) override { eyes.set_enabled(v); }
    bool isAsOriginalScale() const override { return as_original_scale; }
    void setAsOriginalScale(bool v) override { as_original_scale=v; }
    float getOuterRot() const override { return outer_rot.get(); }
    void setOuterRot(float v,float duration,float easing) override {
        const auto call = trace_api("SetOuterRot", v, duration, easing);
        outer_rot.set(finite(v),duration,easing,queuing);
        controllers_dirty_ = true;
    }
    void startWind(float start,float goal,float speed,float low,float high) override { physics->start_wind(start,goal,speed,low,high); }
    void stopWind() override { physics->stop_wind(); }
    void setOuterForce(const char* name,float x,float y,float duration,float easing) override {
        const auto key = checked_name(name);
        const auto call = trace_api("SetOuterForce", name, x, y, duration, easing);
        physics->set_outer_force(key,x,y,duration,easing,queuing);
        controllers_dirty_ = true;
    }
    void getOuterForce(const char* name,float& x,float& y) const override { const auto v=physics->outer_force(checked_name(name));x=v[0];y=v[1]; }
    float getState(const char* name) override {
        const auto key=checked_name(name);
        if(key=="x" || key=="coordX")return coord.state().current[0];
        if(key=="y" || key=="coordY")return coord.state().current[1];
        if(key=="scale")return getScale();
        if(key=="rot")return getRot();
        if(key=="colorR")return float((getColor()>>24)&255);
        if(key=="colorG")return float((getColor()>>16)&255);
        const auto index=std::string("rgba").find(key);
        if(key.size()==1 && index!=std::string::npos)return float((getColor()>>(24-8*index))&255);
        return 0;
    }
    bool isAnimating() const override {
        if(rot.animating() || outer_rot.animating())return true;
        for(const auto* c:{&coord,&scale})if(animating(*c))return true;
        for(const auto& entry:active)if(!loops(*entry.def) || animating(entry.weight))return true;
        const auto held_by_timeline = [&](const std::string& name) {
            return std::any_of(active.begin(), active.end(), [&](const Playing& play) {
                const auto& tracks = play.def->variables;
                return std::any_of(tracks.begin(), tracks.end(),
                    [&](const PsbVariableTrack& track) {
                        // Rev3294 registers any nonempty frame list, including a lone terminator.
                        return !track.frames.empty() && track.label == name;
                    });
            });
        };
        if (mouths_.animating(held_by_timeline)) return true;
        for (const auto& [name, control] : variables) {
            const auto graph = graph_controls_.find(name);
            if (!animating(control) && (graph == graph_controls_.end() || !graph->second.running()) &&
                (selectors_.empty() || !selectors_.animating(name))) continue;
            if (!held_by_timeline(name)) return true;
        }
        return false;
    }
    EmotePlayerHandle clone() override { return EmotePlayerHandle::owning(std::make_shared<Player>(*this)); }
    void assignState(EmotePlayer* source) override {
        if (!source || source == this) return;
        const auto* other = dynamic_cast<const Player*>(source);
        if (!other) throw std::invalid_argument("PSB state assignment requires a PSB player");
        Player staged(*this);
        staged.assign_playback(*other);
        staged.buffer_frame(staged.logical_display_pose());
        swap_animation_state(staged);
        swap_evaluated_frame(staged);
    }
    void setVariable(const char* name, float value, float duration, float easing) override {
        if (!name)
            throw std::invalid_argument("null PSB variable name");
        const auto call = trace_api("SetVariable", name, value, duration, easing);
        if (auto it = write_variable(name, value, duration, easing, queuing); it != variables.end())
            displayed_variables.erase(it->first);
    }
    float getVariable(const char* name) const override {
        if (!name)
            throw std::invalid_argument("null PSB variable name");
        const auto it = variable_buffer_.find(name);
        if (it != variable_buffer_.end()) return it->second;
        const auto published = buffered_pose_.variables.find(name);
        return published == buffered_pose_.variables.end() ? 0.f : published->second;
    }
    void setCoord(float x, float y, float duration, float easing) override {
        const auto call = trace_api("SetCoord", x, y, duration, easing);
        set(coord, {x, y}, duration, easing, queuing);
        controllers_dirty_ = true;
    }
    void setScale(float v, float duration, float easing) override {
        const auto call = trace_api("SetScale", v, duration, easing);
        set(scale, {v}, duration, easing, queuing);
        controllers_dirty_ = true;
    }
    void setColor(std::uint32_t rgba, float duration, float easing) override {
        const auto signed_rgba = rgba <= 0x7fffffffu ? std::int64_t(rgba) : std::int64_t(rgba) - 0x100000000ll;
        const auto call = trace_api("SetColor", static_cast<int>(signed_rgba), duration, easing);
        Values v{};
        for (unsigned i = 0; i < 4; ++i)
            v[i] = float((rgba >> (24 - 8 * i)) & 255);
        set(color, v, duration, easing, queuing);
        controllers_dirty_ = true;
    }
    void setMeshDivisionRatio(float v) override {
        if (finite(v) < 0)
            throw std::invalid_argument("negative E-mote mesh division ratio");
        mesh_ratio = v;
    }
    void setHairScale(float v) override {
        hair_scale = finite(v);
    }
    void setBustScale(float v) override {
        bust_scale = finite(v);
    }
    void playTimeline(const char* name, std::uint32_t flags) override {
        if (flags & ~7u)
            throw PsbError(PsbErrorCode::unsupported, "unsupported E-mote playback flags");
        if (!name)
            throw std::invalid_argument("null PSB timeline name");
        const auto call = trace_api("PlayTimeline", name, static_cast<int>(flags));
        play(name, flags);
    }
    void fadeInTimeline(const char* name, float frames, float easing) override {
        auto active_track = find(name);
        const auto call = trace_api("FadeInTimeline", name, frames, easing);
        if (active_track == active.end() && !timelines.count(timeline_key(name))) return;
        const auto command = eased_command({1}, frames, easing);
        Playing* t = nullptr;
        if (active_track == active.end()) {
            t = play(name, 3u);
            if (!t)
                return;
            set(t->weight, {0}, 0, 0);
        } else {
            t = &*active_track;
        }
        t->weight.set_command(command, queuing);
        t->fading_out = false;
    }
    void fadeOutTimeline(const char* name, float frames, float easing) override {
        auto t = find(name);
        const auto call = trace_api("FadeOutTimeline", name, frames, easing);
        if (t != active.end()) {
            set(t->weight, {0}, frames, easing, queuing);
            t->fading_out = true;
        }
    }
    bool isTimelinePlaying(const char* name) const override {
        if (!name)
            return false;
        const auto key = timelines.find(timeline_key(name));
        return key != timelines.end() &&
               std::any_of(active.begin(), active.end(),
                           [&](const Playing& t) { return t.def == key->second; });
    }
    void stopTimeline(const char* name) override {
        if (!name)
            throw std::invalid_argument("null PSB timeline name");
        const auto call = trace_api("StopTimeline", name);
        if (*name == '\0') {
            active.clear();
            return;
        }
        if (auto it = find(name); it != active.end())
            active.erase(it);
    }
    void progress(float delta) override {
        const auto call = trace_api("CalcLayerFrameInfo", delta);
        if (api_log.is_replaying()) delta = psb::replay_api_log_frame(api_log, *this, delta);
        if (finite(delta) < 0)
            throw std::invalid_argument("negative E-mote time step");
        if (delta > 4096 * 1.1f)
            throw PsbError(PsbErrorCode::limit, "E-mote playback step budget exceeded");
        if (!orbits_.empty())
            orbits_.advance(delta,[&](const std::string& key, float value, float duration) {
                write_variable(key,value,duration,0,queuing);
            });
        for (auto t = active.begin(); t != active.end();) {
            float target = finite(t->forward->current_frame() + delta);
            const bool loop = loops(*t->def);
            auto tick_tracks = [&] {
                if (!t->differential)
                    return;
                for (auto& entry : t->offsets)
                    tick(entry.second, delta);
                tick(t->weight, delta);
            };
            if (loop) {
                tick_tracks();
                unsigned wraps = 0;
                while (target >= t->def->loop_end) {
                    if (++wraps > 1024)
                        throw PsbError(PsbErrorCode::limit, "E-mote loop crossing budget exceeded");
                    advance(*t, float(t->def->loop_end), false);
                    target = float(t->def->loop_begin + target - t->def->loop_end);
                    cue(*t, float(t->def->loop_begin));
                    t->loop_cued = true;
                }
            }
            advance(*t, target, true);
            if (!loop)
                tick_tracks();
            const bool weight_finished = !t->weight.queued_commands() && !t->weight.state().state;
            if ((!loop && target >= t->end) || (t->fading_out && weight_finished))
                t = active.erase(t);
            else
                ++t;
        }
        for(auto& entry:differences)tick(entry.second,delta);
        const bool process = delta > 0 || controllers_dirty_;
        float remaining = delta;
        while (remaining > 0 || controllers_dirty_) {
            const float step = std::min(remaining, 1.1f);
            controllers_dirty_ = false;
            eyes.advance(step);
            for (auto& [name, graph] : graph_controls_) {
                if (!graph.running()) continue;
                auto& receiver = variables.at(name);
                auto sample = receiver.state().current[0];
                graph.process(sample,step);
                set(receiver,{sample},0,0);
            }
            mouths_.process(step);
            selectors_.process(step,variables);
            for (auto& entry : variables) tick(entry.second, step);
            tick(coord, step);
            tick(color, step);
            tick(scale, step);
            rot.advance(step);
            tick(grayscale, step);
            outer_rot.advance(step);
            remaining -= step;
        }
        if (process) refresh_variable_buffer();
        buffer_frame(current_pose());
        if (delta == 0) {
            displayed_variables.clear();
            return;
        }
        advance_physics(delta, buffered_pose_);
    }
    void skip() override {
        const auto call = trace_api("Skip ");
        finish(false);
    }
    void step() override {
        const auto call = trace_api("Step ");
        finish(true);
    }
    void pass() override {
        const auto call = trace_api("Pass ");
        for (auto t = active.begin(); t != active.end();) {
            if (loops(*t->def)) {
                ++t;
                continue;
            }
            if (t->differential) {
                if (!(t->flags() & 4u)) {
                    set(t->weight, {0}, 20, 0, queuing);
                    t->fading_out = true;
                    pass_remaining(*t);
                    t->passed = true;
                    t->forward->suppress_instant_tracks();
                }
                ++t;
            } else {
                pass_remaining(*t);
                if (t->skip_instant) ++t;
                else t = active.erase(t);
            }
        }
    }
    psb::Pose display_pose() const {
        if (second_eye_) return selected_buffer();
        return logical_display_pose();
    }
    psb::Pose logical_display_pose() const {
        auto pose = current_pose();
        // Keep the evaluated channel values visible until the next Progress.
        for (const auto& sample : displayed_variables) pose.variables[sample.first] = sample.second;
        return pose;
    }
    void draw(const psb::Pose& pose, MutableRgbaPixels dst) const {
        if (renderer_) renderer_->render(psb::prepare_gpu_frame(model,pose,dst.width,dst.height),dst);
        else psb::composite(*model, pose, dst);
    }
    std::optional<RgbaImage> draw_image(const psb::Pose& pose, std::uint32_t width, std::uint32_t height) const {
        if (!renderer_) return std::nullopt;
        return renderer_->render_image(psb::prepare_cached_gpu_frame(model,pose,width,height,grid_cache_));
    }

private:
    class ApiCall {
    public:
        explicit ApiCall(std::uint32_t& depth) noexcept : depth_(depth) { ++depth_; }
        ApiCall(const ApiCall&) = delete;
        ApiCall& operator=(const ApiCall&) = delete;
        ~ApiCall() { --depth_; }
    private:
        std::uint32_t& depth_;
    };

    template<class... Args>
    ApiCall trace_api(const char* command, Args... args) {
        if (api_log.is_recording() && api_depth == 0) {
            if constexpr (sizeof...(Args) == 0) {
                api_log.append_record(command, api_depth);
            } else {
                psb::ApiLogRecord record(command);
                (record.append(args), ...);
                api_log.append_record(record.text(), api_depth);
            }
        }
        return ApiCall(api_depth);
    }

    void assign_playback(const Player& source) {
        coord = source.coord;
        scale = source.scale;
        color = source.color;
        grayscale = source.grayscale;
        rot = source.rot;
        outer_rot = source.outer_rot;
        mesh_ratio = source.mesh_ratio;
        hair_scale = source.hair_scale;
        bust_scale = source.bust_scale;
        parts_scale = source.parts_scale;
        queuing = source.queuing;
        as_original_scale = source.as_original_scale;
        hidden = source.hidden;
        smoothing = source.smoothing;
        stereovision_->assign(source.stereovision_->settings());
        physics->assign_controls(*source.physics);
        orbits_ = source.orbits_;
        selectors_.assign_controls(source.selectors_);
        mouths_.assign_controls(source.mouths_);
        for (auto& [name,graph] : graph_controls_) {
            const auto other = source.graph_controls_.find(name);
            if (other != source.graph_controls_.end() && routes.at(name) == source.routes.at(name))
                graph.assign_playback(other->second);
        }
        if (model == source.model) eyes.share_random_state(source.eyes);
        variable_buffer_ = source.variable_buffer_;
        for (const auto& [name, controller] : source.variables) {
            const auto origin = source.route_for(name);
            const auto target = route_for(name);
            if (origin != target || target == VariableRoute::physics) continue;
            variables.insert_or_assign(name, controller);
        }
        if (variables.size() > 4096) throw std::length_error("PSB variable budget exceeded");
        active.clear();
        for (const auto& play_state : source.active) {
            const auto* name = play_state.def->label.c_str();
            auto* dest = play(name, play_state.flags() | 1u);
            if (!dest) continue;
            advance(*dest, play_state.forward->current_frame(), true);
            dest->weight = play_state.weight;
            dest->fading_out = play_state.fading_out;
            for (auto& [key, offset] : dest->offsets) {
                const auto previous = play_state.offsets.find(key);
                if (previous != play_state.offsets.end()) offset = previous->second;
            }
        }
        controllers_dirty_ = controllers_dirty_ || source.controllers_dirty_;
        // AssignState keeps destination solver history. Discard its previously
        // displayed sample so that this frame reflects the transferred m_varBuf.
        displayed_variables.clear();
    }
    void swap_animation_state(Player& staged) {
        using std::swap;
        swap(variables, staged.variables);
        swap(user_transitions_, staged.user_transitions_);
        swap(variable_buffer_, staged.variable_buffer_);
        swap(graph_controls_, staged.graph_controls_);
        swap(selectors_, staged.selectors_);
        swap(mouths_, staged.mouths_);
        swap(orbits_, staged.orbits_);
        swap(active, staged.active);
        swap(physics, staged.physics);
        swap(displayed_variables, staged.displayed_variables);
        swap(eyes, staged.eyes);
        swap(differences, staged.differences);
        swap(coord, staged.coord);
        swap(scale, staged.scale);
        swap(color, staged.color);
        swap(rot, staged.rot);
        swap(grayscale, staged.grayscale);
        swap(outer_rot, staged.outer_rot);
        swap(mesh_ratio, staged.mesh_ratio);
        swap(hair_scale, staged.hair_scale);
        swap(bust_scale, staged.bust_scale);
        swap(parts_scale, staged.parts_scale);
        swap(hidden, staged.hidden);
        swap(smoothing, staged.smoothing);
        swap(queuing, staged.queuing);
        swap(as_original_scale, staged.as_original_scale);
        swap(controllers_dirty_, staged.controllers_dirty_);
        // Preserve the model's bindings and the last applied frame. The next
        // evaluation reflects the newly assigned stereovision settings.
        stereovision_->assign(staged.stereovision_->settings());
    }
    void swap_evaluated_frame(Player& staged) {
        using std::swap;
        swap(buffered_pose_, staged.buffered_pose_);
        swap(second_eye_, staged.second_eye_);
        swap(motion_frame_, staged.motion_frame_);
        swap(buffered_hidden_, staged.buffered_hidden_);
        swap(visibility_changed_, staged.visibility_changed_);
    }

    void refresh_variable_buffer() {
        for (const auto& [name, receiver] : variables)
            variable_buffer_[name] = receiver.state().current[0];
        eyes.apply(variable_buffer_);
        mouths_.publish(variable_buffer_);
    }
    psb::Pose current_pose() const {
        psb::Pose pose;
        pose.variables = variable_buffer_;
        for (const auto& t : active) {
            const float weight = t.weight.state().current[0];
            for (const auto& v : t.offsets)
                pose.variables[v.first] += v.second.state().current[0] * weight;
        }
        for(const auto& entry:differences)pose.variables[entry.first.second]+=entry.second.state().current[0];
        metadata->reflect_clamps(pose);
        pose.rot=rot.get();pose.grayscale=getGrayscale();
        pose.x = coord.state().current[0];
        pose.y = coord.state().current[1];
        pose.scale = scale.state().current[0];
        if (as_original_scale) {
            const float base = static_cast<float>(model->primary_archive().scale);
            if (base == 0) throw PsbError(PsbErrorCode::invalid, "zero PSB original scale");
            pose.scale = finite(pose.scale / base);
        }
        pose.color = color.state().current;
        pose.mesh_ratio = mesh_ratio;
        // PSB atlases are loaded at construction with the default linear
        // filter. SetSmoothing only changes the flag used for new textures.
        pose.smoothing = true;
        return pose;
    }

    const psb::Pose& selected_buffer() const noexcept {
        return second_eye_ && getStereovisionRenderScreen() ? *second_eye_ : buffered_pose_;
    }
    void buffer_frame(psb::Pose pose, bool rebuild = false) {
        auto secondary = stereovision_->apply(pose);
        motion_frame_.evaluate(*model, pose, rebuild ? nullptr : &buffered_pose_,
                               visibility_changed_ || hidden != buffered_hidden_);
        buffered_pose_ = std::move(pose);
        second_eye_ = std::move(secondary);
        buffered_hidden_ = hidden;
        visibility_changed_ = false;
    }
    void advance_physics(float frames, const psb::Pose& pose) {
        if (!physics) return;
        psb::PointShapes points;
        bool refresh_points = false;
        if (!physics->empty()) {
            if (!physics_point_labels_ready_) {
                physics_point_labels_ = physics->point_labels();
                try {
                    physics_point_path_ = psb::compile_point_paths(*model, physics_point_labels_);
                } catch (...) {
                    physics_point_path_.reset();
                }
                physics_point_labels_ready_ = true;
            }
            if (point_pose_ && same_pose(*point_pose_, pose)) {
                points = point_cache_;
            } else if (physics_point_path_) {
                points = psb::point_shapes(*model, pose, *physics_point_path_);
                refresh_points = true;
            } else {
                points = psb::point_shapes(*model, pose, physics_point_labels_);
                refresh_points = true;
            }
        }
        physics->advance(frames, points, pose.x, pose.y, hair_scale, bust_scale, pose.scale, parts_scale, pose.rot, getOuterRot());
        if (refresh_points) {
            point_cache_ = std::move(points);
            point_pose_ = pose;
        }
        // Archive logical values so restoring the evaluated pose maps the
        // physical channels for each eye exactly once.
        const auto logical = second_eye_ && !physics->variables().empty()
            ? std::optional<psb::Pose>(current_pose()) : std::nullopt;
        const auto& reflected = logical ? logical->variables : pose.variables;
        displayed_variables.clear();
        for (const auto& output : physics->variables()) {
            const auto previous = reflected.find(output.first);
            displayed_variables.emplace(output.first, previous == reflected.end() ? 0.f : previous->second);
        }
        publish_physics_variables();
    }
    void publish_physics_variables() {
        for (const auto& output : physics->variables()) {
            // Physics channels can be absent from the animator's variableList.
            auto found = variables.find(output.first);
            if (found == variables.end())
                found = variables.emplace(output.first, channel(1)).first;
            set(found->second, {output.second}, 0, 0);
            variable_buffer_[output.first] = output.second;
        }
    }

    std::shared_ptr<const PsbModel> model;
    std::shared_ptr<PsbFrameRenderer> renderer_;
    mutable psb::GpuGridCache grid_cache_;
    // The native constructors start at one, including Clone. This ownership
    // count belongs to the Player instance and is outside its pose state.
    std::uint32_t references_ = 1;
    EmoteApiLog api_log{0, 1.0f};
    std::uint32_t api_depth = 0;
    std::map<std::string, const PsbTimeline*, std::less<>> timelines;
    VariableNames instant;
    VariableRoutes routes;
    VariableNames user_transitions_;
    ChannelMap variables;
    psb::PhysicsValues variable_buffer_;
    std::map<std::string,psb::GraphControl,std::less<>> graph_controls_;
    psb::SelectorControls selectors_;
    psb::MouthControls mouths_;
    psb::OrbitControls orbits_;

    VariableRoute route_for(std::string_view name) const {
        const auto found = routes.find(name);
        if (found != routes.end()) return found->second;
        return user_transitions_.count(name) ? VariableRoute::transition : VariableRoute::immediate;
    }
    ChannelMap::iterator write_variable(std::string_view name, float value, float duration, float easing,
                                        bool append = false) {
        if (name.size() > 4096) throw std::length_error("PSB name exceeds text limit");
        auto it = variables.find(name);
        controllers_dirty_ = true;
        const auto route = route_for(name);
        if (route == VariableRoute::eye || route == VariableRoute::brow) {
            const auto command = eased_command({finite(value)},finite(duration),easing);
            auto sample = it->second.state().current[0];
            graph_controls_.at(it->first).command(sample,value,duration,command.exponent,append);
            set(it->second,{sample},0,0);
            return it;
        }
        if (!selectors_.empty()) {
            if (route == VariableRoute::selector) {
                const auto command = eased_command({finite(value)},finite(duration),easing);
                selectors_.command(name,value,duration,command.exponent,append,variables);
                return it;
            }
            if (route == VariableRoute::transition && selectors_.owns(name)) return variables.end();
        }
        if (route == VariableRoute::mouth || route == VariableRoute::mouth_talk) {
            finite(duration);
            const auto command = eased_command({finite(value)}, route == VariableRoute::mouth ? 0.f : duration, easing);
            mouths_.command(name, command, append);
            return it;
        }
        if (route == VariableRoute::immediate || route == VariableRoute::physics) {
            finite(value);
            finite(duration);
            finite(easing);
            if (route == VariableRoute::physics) return variables.end();
            if (it == variables.end()) {
                if (variables.size() >= 4096) throw std::length_error("PSB variable budget exceeded");
                it = variables.emplace(std::string(name), channel(1)).first;
            }
            // Zero duration clears both the active interpolation and the queued commands.
            set(it->second, {value}, 0, 0);
            if (route == VariableRoute::immediate) variable_buffer_[it->first] = value;
        } else {
            if (it == variables.end()) {
                if (variables.size() >= 4096) throw std::length_error("PSB variable budget exceeded");
                it = variables.emplace(std::string(name), channel(1)).first;
            }
            set(it->second, {value}, duration, easing, append);
        }
        return it;
    }
    Plays active;
    std::optional<psb::PlayerMetadata> metadata;
    std::map<std::pair<std::string,std::string>,Controller> differences;
    psb::Rotation rot,outer_rot;
    Controller grayscale=channel(1);
    float parts_scale=1;
    bool hidden=false,smoothing=true,queuing=false,as_original_scale=false;
    bool controllers_dirty_ = false;
    static bool animating(const Controller& c) { return c.state().state!=0 || c.queued_commands()!=0; }
    static std::string checked_name(const char* value) {
        if(!value)throw std::invalid_argument("null PSB name");
        const auto length=std::char_traits<char>::length(value);
        if(length>4096)throw std::length_error("PSB name exceeds text limit");
        return std::string(value,length);
    }
    std::optional<psb::Physics> physics;
    // Render-only overrides. Version 1 snapshots call this map "displayed_physics".
    psb::PhysicsValues displayed_variables;
    psb::BlinkControls eyes;
    Controller coord = channel(2), scale = channel(1, {1}), color = channel(4, {128, 128, 128, 255});
    float mesh_ratio = 1, hair_scale = 1, bust_scale = 1;
    std::optional<psb::Stereovision> stereovision_;
    psb::Pose buffered_pose_;
    std::optional<psb::Pose> second_eye_;
    psb::MotionFrameState motion_frame_;
    std::optional<psb::Pose> point_pose_;
    psb::PointShapes point_cache_;
    std::vector<std::string> physics_point_labels_;
    std::optional<psb::PointPath> physics_point_path_;
    bool physics_point_labels_ready_ = false;
    bool buffered_hidden_ = false, visibility_changed_ = false;
    Plays::iterator find(const char* name) {
        if (!name)
            throw std::invalid_argument("null PSB timeline name");
        const auto key = timelines.find(timeline_key(name));
        if (key == timelines.end())
            return active.end();
        return std::find_if(active.begin(), active.end(),
                            [&](const Playing& t) { return t.def == key->second; });
    }
    Playing* play(const char* name, std::uint32_t flags) {
        if (!name)
            throw std::invalid_argument("null PSB timeline name");
        if (!(flags & 1u))
            active.clear();
        const auto d = timelines.find(timeline_key(name));
        if (d == timelines.end())
            return nullptr;
        // Multi-play re-cues the same entry without changing sibling order.
        auto existing = find(name);
        Playing t;
        t.def = d->second;
        t.differential = (flags & 2u) != 0;
        t.skip_instant = (flags & 4u) != 0;
        cue(t);
        if (existing != active.end()) {
            *existing = std::move(t);
            return &*existing;
        }
        active.push_back(std::move(t));
        return &active.back();
    }
    void cue(Playing& t, float start = 0) {
        std::vector<EmoteTimelineTrack> tracks;
        t.channels.clear();

        t.end = std::max(0.f, float(t.def->last_time));
        for (const auto& v : t.def->variables) {
            if (v.frames.empty())
                continue;
            if (v.frames.back().content)
                throw PsbError(PsbErrorCode::unsupported, "E-mote timeline lacks terminal lookahead");
            if (v.frames.size() == 1)
                continue;
            EmoteTimelineTrack track;
            track.name = v.label;
            track.flag = instant.count(v.label) ? 1u : 0u;
            track.logical_count = static_cast<std::uint32_t>(v.frames.size() - 1);
            for (const auto& f : v.frames)
                track.records.push_back({float(f.time), std::uint8_t(f.type == 0),
                                         f.content ? float(f.content->value) : 0.f,
                                         f.content ? float(f.content->easing) : 0.f});
            if (t.def->last_time < 0)
                t.end = std::max(t.end, track.records.back().time);
            t.channels.push_back(v.label);
            if ((t.flags() & 4u) && track.flag) {
                tracks.push_back(std::move(track));
                continue;
            }
            const bool offset = t.differential && !track.flag;
            if (offset)
                t.offsets.emplace(v.label, channel(1));
            while (track.cursor + 1 < track.logical_count &&
                   track.records[track.cursor + 1].time <= start)
                ++track.cursor;
            auto selected = track.cursor;
            while (selected && track.records[selected].skip_flag)
                --selected;
            const auto& key = track.records[selected];
            if (!key.skip_flag && key.time <= start && !(t.passed && track.flag)) {
                const auto duration = std::max(0.f, track.records[selected + 1].time - start - 1);
                if (offset) set(t.offsets.at(v.label), {key.value}, duration, key.easing, queuing);
                else write_variable(v.label, key.value, duration, key.easing, queuing);
            }
            tracks.push_back(std::move(track));
        }
        t.forward.emplace(std::move(tracks), t.flags(), start);
    }
    void pass_remaining(Playing& t) {
        // Pass submits remaining records directly with their authored
        // time as the command duration (7992d8..7992e8).
        std::size_t slot = 0;
        for (const auto& v : t.def->variables) {
            if (v.frames.size() < 2)
                continue;
            const auto cursor = t.forward->cursor(slot++);
            if (t.differential && !instant.count(v.label))
                continue;
            for (auto index = std::size_t(cursor) + 1; index < v.frames.size(); ++index) {
                const auto& f = v.frames[index];
                if (f.type != 0 && f.content)
                    setVariable(v.label.c_str(), float(f.content->value), float(f.time),
                                float(f.content->easing));
            }
        }
    }
    void advance(Playing& t, float frame, bool inclusive) {
        std::vector<std::reference_wrapper<Controller>> refs;
        if (t.differential)
            for (const auto& name : t.channels)
                refs.push_back(instant.count(name) ? variables.at(name) : t.offsets.at(name));
        EmoteScalarTimelineSink sink(
            std::move(refs),
            [&](std::string_view n, float v, float d, float e) {
                write_variable(n, v, d, e, queuing);
            },
            [&] { return queuing; });
        t.forward->forward(frame, inclusive, sink);
    }
    void finish(bool step) {
        const bool has_offsets = !differences.empty() || std::any_of(active.begin(), active.end(),
            [](const Playing& t) { return !t.offsets.empty(); });
        std::optional<psb::Pose> previous;
        if (has_offsets) previous = current_pose();
        for (auto t = active.begin(); t != active.end();) {
            if (!loops(*t->def) || (step && t->fading_out)) {
                advance(*t, t->end, true);
                t = active.erase(t);
            } else {
                if (step && !t->loop_cued) {
                    const float distance = float(t->def->loop_end) - t->forward->current_frame();
                    advance(*t, float(t->def->loop_end), false);
                    cue(*t, float(t->def->loop_begin));
                    t->loop_cued = true;
                    advance(*t, float(t->def->loop_begin), true);
                    if (t->differential) {
                        tick(t->weight, distance);
                        for (auto& e : t->offsets) tick(e.second, distance);
                    }
                }
                t->weight.skip();
                ++t;
            }
        }
        rot.skip();outer_rot.skip();
        for(auto& entry:differences)entry.second.skip();
        coord.skip();
        scale.skip();
        color.skip();
        mouths_.skip();
        selectors_.skip(variables);
        for (auto& [name,graph] : graph_controls_) {
            if (!graph.running()) continue;
            auto& receiver = variables.at(name);
            auto sample = receiver.state().current[0];
            graph.skip(sample);
            set(receiver,{sample},0,0);
        }
        for (auto& e : variables)
            e.second.skip();
        if (physics) {
            physics->reset();
            // Control queries see the reset now. The layer keeps its evaluated
            // samples until Progress, including after a zero-time evaluation.
            for (const auto& output : physics->variables()) {
                if (displayed_variables.count(output.first)) continue;
                if (!previous) previous = current_pose();
                const auto sample = previous->variables.find(output.first);
                displayed_variables.emplace(output.first, sample == previous->variables.end() ? 0.f : sample->second);
            }
            publish_physics_variables();
        }
        if (has_offsets) {
            // Ending or rewinding a differential timeline also changes the
            // effective pose between evaluations. Keep only the affected samples.
            const auto next = current_pose();
            for (const auto& [name, value] : previous->variables) {
                const auto sample = next.variables.find(name);
                if (sample == next.variables.end() || sample->second != value)
                    displayed_variables.try_emplace(name, value);
            }
        }
    }
};
class Producer final : public EmoteSurfaceProducer {
public:
    Producer(std::shared_ptr<const PsbModel> model, std::function<std::uint32_t()> clock,
             std::shared_ptr<PsbFrameRenderer> renderer)
        : owner_(EmotePlayerHandle::owning(std::make_shared<Player>(model, std::move(renderer)))),
          clock_(std::move(clock)), model_(std::move(model)) {
        if (!clock_)
            throw std::invalid_argument("PSB producer requires a clock");
    }
    EmotePlayer* player() noexcept override {
        cached_pose_.reset();
        return owner_.owned_player();
    }
    void set_framebuffer_size(std::uint32_t w, std::uint32_t h) override {
        if (!w || !h || w > 8192 || h > 8192)
            throw std::length_error("invalid PSB framebuffer dimensions");
        cached_pose_.reset();
        width_ = w;
        height_ = h;
    }
    std::uint32_t clock_ms() override {
        return clock_();
    }
    void progress(float f) override {
        cached_pose_.reset();
        live_player().progress(f);
    }
    void render_surface(MutableRgbaPixels p) override {
        pending_ready_ = false;
        if (p.width != width_ || p.height != height_)
            throw std::invalid_argument("PSB framebuffer dimensions changed");
        const auto row = std::size_t(p.width)*4;
        if (!p.width || !p.height || !p.data || p.row_bytes < row || p.row_bytes > p.size/p.height)
            throw PsbError(PsbErrorCode::invalid,"invalid PSB output rows");
        const auto& player = live_player();
        if (player.isHidden()) {
            cached_pose_.reset();
            for (unsigned y=0; y<p.height; ++y) std::fill_n(p.data+y*p.row_bytes,row,0);
            return;
        }
        psb::Pose pose;
        bool eligible = false;
        if (cached_pose_) {
            pose = std::move(*cached_pose_);
            eligible = cached_eligible_;
            cached_pose_.reset();
        } else {
            pose = player.display_pose();
            eligible = pending_.prepare(pose,p.width,p.height);
        }
        const auto image = eligible && last_.matches(pending_,pose) ? completed_.lock() : nullptr;
        if (image && image->pixels.content_available()) {
            for (unsigned y=0; y<p.height; ++y)
                std::memmove(p.data+y*p.row_bytes,image->pixels.data()+y*row,row);
        } else {
            player.draw(pose,p);
        }
        if (eligible) {
            pending_.rendered();
            pending_.variables.swap(pose.variables);
            pending_ready_ = true;
        }
    }
    std::optional<RgbaImage> render_surface_image(std::uint32_t w, std::uint32_t h) override {
        const auto& player = live_player();
        if (!player.has_frame_renderer()) return std::nullopt;
        pending_ready_ = false;
        if (w != width_ || h != height_)
            throw std::invalid_argument("PSB framebuffer dimensions changed");
        if (!w || !h)
            throw PsbError(PsbErrorCode::invalid, "invalid PSB output rows");
        if (player.isHidden()) {
            cached_pose_.reset();
            return std::nullopt;
        }
        psb::Pose pose;
        bool eligible = false;
        if (cached_pose_) {
            pose = std::move(*cached_pose_);
            eligible = cached_eligible_;
            cached_pose_.reset();
        } else {
            pose = player.display_pose();
            eligible = pending_.prepare(pose, w, h);
        }
        const auto image = eligible && last_.matches(pending_, pose) ? completed_.lock() : nullptr;
        std::optional<RgbaImage> out;
        if (image && image->pixels.content_available()) {
            out = *image;
        } else {
            out = player.draw_image(pose, w, h);
            if (!out) return std::nullopt;
        }
        if (eligible) {
            pending_.rendered();
            pending_.variables.swap(pose.variables);
            pending_ready_ = true;
        }
        return out;
    }
    std::shared_ptr<const psb::GpuFramePlan> frame_plan(std::uint32_t w, std::uint32_t h) override {
        if (!w || !h || w > 8192 || h > 8192) return nullptr;
        if (!model_) return nullptr;
        const auto& player = live_player();
        if (player.isHidden()) {
            auto empty = std::make_shared<psb::GpuFramePlan>();
            empty->model = model_;
            empty->width = w;
            empty->height = h;
            empty->clear = {0, 0, 0, 0};
            return empty;
        }
        auto pose = player.display_pose();
        if (plan_pose_ && plan_cache_value_ && plan_width_ == w && plan_height_ == h &&
            same_pose(*plan_pose_, pose)) {
            return plan_cache_value_;
        }
        auto plan = std::make_shared<psb::GpuFramePlan>(
            psb::prepare_cached_gpu_frame(model_, pose, w, h, plan_cache_));
        plan_pose_ = std::move(pose);
        plan_width_ = w;
        plan_height_ = h;
        plan_cache_value_ = plan;
        return plan;
    }
    bool try_reuse_completed_frame(const std::shared_ptr<const RgbaImage>& backing) override {
        pending_ready_=false;
        cached_pose_.reset();
        if (!backing || !backing->pixels.content_available() || completed_.lock()!=backing) {
            // Direct render_surface() also has a weak copy-cache. Never copy a
            // superseded backing after an edit or a restored cold signature.
            completed_.reset();
            return false;
        }
        const auto& player = live_player();
        if (player.isHidden()) return false;
        auto pose=player.display_pose();
        const bool eligible=pending_.prepare(pose,width_,height_);
        if (eligible && last_.matches(pending_,pose)) return true;
        cached_eligible_=eligible;
        cached_pose_=std::move(pose);
        return false;
    }
    void completed_frame(std::shared_ptr<const RgbaImage> image) noexcept override {
        cached_pose_.reset();
        completed_.reset();
        if (pending_ready_ && image && image->width == pending_.width && image->height == pending_.height
                && image->pixels.size() == std::size_t(image->width)*image->height*4) {
            last_.swap(pending_);
            completed_ = std::move(image);
        }
        pending_ready_ = false;
        pending_.variables.clear();
    }
    std::unique_ptr<EmoteSurfaceProducer> clone() const override {
        return std::unique_ptr<Producer>(new Producer(*this));
    }

private:
    Producer(const Producer& source)
        : owner_(EmotePlayerHandle::owning(std::make_shared<Player>(source.live_player()))),
          clock_(source.clock_), model_(source.model_), width_(source.width_), height_(source.height_) {}
    Player& live_player() const {
        auto* const player = owner_.owned_player();
        if (!player) throw std::logic_error("PSB Surface Player is retired");
        return static_cast<Player&>(*player);
    }
    EmotePlayerHandle owner_;
    std::function<std::uint32_t()> clock_;
    std::shared_ptr<const PsbModel> model_;
    psb::GpuGridCache plan_cache_;
    std::optional<psb::Pose> plan_pose_;
    std::shared_ptr<const psb::GpuFramePlan> plan_cache_value_;
    std::uint32_t plan_width_ = 0, plan_height_ = 0;
    std::uint32_t width_ = 0, height_ = 0;
    psb::FrameSignature last_, pending_;
    std::weak_ptr<const RgbaImage> completed_;
    std::optional<psb::Pose> cached_pose_;
    bool cached_eligible_ = false;
    bool pending_ready_ = false;
};
} // namespace
std::string capture_psb_player(const EmotePlayer& value) {
    const auto* player=dynamic_cast<const Player*>(&value);
    if(!player)throw std::invalid_argument("only the actual PSB backend can save Player state");
    return psb::encode_state(player->capture_state());
}
void restore_psb_player(EmotePlayer& value,std::string_view bytes) {
    auto* player=dynamic_cast<Player*>(&value);
    if(!player)throw std::invalid_argument("only the actual PSB backend can restore Player state");
    player->restore_state(psb::decode_state(bytes));
}
bool psb_player_supports(std::string_view name, const PsbFrameRenderer* renderer) noexcept {
    if (name == "render") return renderer && renderer->supports_current_target();
    const auto& registered = emote_player_methods();
    return std::any_of(registered.begin(), registered.end(), [&](const auto& info) {
        return info.lua_name == name && has_method(info.method);
    });
}
std::unique_ptr<EmoteSurfaceProducer> make_psb_surface_producer(std::shared_ptr<const PsbModel> model,
                                                                std::function<std::uint32_t()> clock,
                                                                std::shared_ptr<PsbFrameRenderer> renderer) {
    return std::make_unique<Producer>(std::move(model), std::move(clock),std::move(renderer));
}
} // namespace serica
