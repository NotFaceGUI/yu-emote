// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_player_metadata.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace serica::psb {
namespace {
std::string label(const PsbValue& record) {
    const auto* field = record.find("label");
    return field && field->kind == PsbValue::Kind::string ? field->string : std::string{};
}
float scalar(const PsbValue* v) {
    if (!v || v->kind == PsbValue::Kind::null) return 0;
    double n = 0;
    if (v->kind == PsbValue::Kind::integer) n = static_cast<double>(v->integer);
    else if (v->kind == PsbValue::Kind::real) n = v->real;
    else if (v->kind == PsbValue::Kind::boolean) n = v->boolean ? 1 : 0;
    else throw PsbError(PsbErrorCode::invalid, "invalid PSB reflection number");
    if (!std::isfinite(n) || std::abs(n) > std::numeric_limits<float>::max())
        throw PsbError(PsbErrorCode::invalid, "PSB reflection number exceeds float range");
    return static_cast<float>(n);
}
}
PlayerMetadata::PlayerMetadata(const PsbModel& model) : scale_(static_cast<float>(model.scale)) {
    if (scalar(model.metadata.find("mirror")) != 0) {
        const auto* control = model.metadata.find("mirrorControl");
        const auto* list = control ? control->find("variableMatchList") : nullptr;
        if (list && list->kind != PsbValue::Kind::null) {
            if (list->kind != PsbValue::Kind::array || list->array.size() > 4096)
                throw PsbError(PsbErrorCode::invalid, "invalid PSB mirror variable list");
            for (const auto& pattern : list->array) {
                if (pattern.kind != PsbValue::Kind::string || pattern.string.size() > 4096 ||
                    pattern.string.find('\0') != std::string::npos)
                    throw PsbError(PsbErrorCode::invalid, "invalid PSB mirror pattern");
                mirror_patterns_.push_back(pattern.string);
            }
        }
    }
    if (const auto* list = model.metadata.find("clampControl"); list && list->kind != PsbValue::Kind::null) {
        if (list->kind != PsbValue::Kind::array || list->array.size() > 4096)
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote clamp control list");
        std::set<std::string, std::less<>> written;
        for (const auto& row : list->array) {
            if (row.kind != PsbValue::Kind::object)
                throw PsbError(PsbErrorCode::invalid, "invalid E-mote clamp record");
            if (!scalar(row.find("enabled"))) continue;
            auto axis = [&](const char* key, const char* alias) -> const std::string& {
                const auto* field = row.find(key);
                if (!field) field = row.find(alias);
                if (!field || field->kind != PsbValue::Kind::string || field->string.empty() ||
                    field->string.size() > 4096 || field->string.find('\0') != std::string::npos)
                    throw PsbError(PsbErrorCode::invalid, "invalid E-mote clamp variable");
                return field->string;
            };
            const auto* type = row.find("type");
            if (!type || type->kind != PsbValue::Kind::integer || !row.find("min") || !row.find("max"))
                throw PsbError(PsbErrorCode::invalid, "invalid E-mote clamp parameters");
            if (type->integer != 0 && type->integer != 1) continue;
            const auto minimum = scalar(row.find("min"));
            const auto span = scalar(row.find("max")) - minimum;
            if (!std::isfinite(span))
                throw PsbError(PsbErrorCode::invalid, "invalid E-mote clamp range");
            const auto& x = axis("var_lr", "labelX");
            const auto& y = axis("var_ud", "labelY");
            if (span == 0) continue;
            overlapping_clamps_ |= written.count(x) != 0 || written.count(y) != 0;
            written.insert(x);
            written.insert(y);
            clamps_.push_back({x, y, minimum, span, static_cast<int>(type->integer)});
        }
    }
    clear_color_ = (std::uint32_t(model.clear_color[0]) << 24)
                 | (std::uint32_t(model.clear_color[1]) << 16)
                 | (std::uint32_t(model.clear_color[2]) << 8);
    for (const auto& timeline : model.timelines)
        (timeline.diff ? diff_ : main_).push_back(timeline.label);
    if (const auto* profile = model.metadata.find("charaProfile");
        profile && profile->kind == PsbValue::Kind::object) {
        has_profile_ = true;
        height_ = scalar(profile->find("height"));
        // pixelMarker is the Rev3294 key. Also admit the requested profile spelling.
        auto* markers = profile->find("pixelMarker");
        if (!markers) markers = profile->find("profile");
        if (markers)
            for (const auto& item : markers->object)
                markers_.push_back({item.first, scalar(&item.second)});
    }
    // InitVariable keeps the first variable position and prepends later groups
    // of frames. Gather then reverse the groups to avoid quadratic insertion.
    std::map<std::string, std::size_t, std::less<>> indices;
    std::vector<std::vector<const PsbValue*>> groups;
    if (const auto* list = model.metadata.find("variableList")) {
        for (const auto& record : list->array) {
            auto key = label(record);
            const auto added = indices.emplace(key, variables_.size());
            if (added.second) {
                variables_.push_back({std::move(key), {}});
                groups.emplace_back();
            }
            if (const auto* frames = record.find("frameList"))
                groups[added.first->second].push_back(frames);
        }
    }
    for (std::size_t i = 0; i < groups.size(); ++i)
        for (auto it = groups[i].rbegin(); it != groups[i].rend(); ++it)
            for (const auto& frame : (*it)->array) {
                const auto* value = frame.find("frame");
                if (!value) value = frame.find("value");
                variables_[i].frames.push_back({label(frame), scalar(value)});
            }
}
void PlayerMetadata::reflect_clamps(Pose& pose) const {
    if (clamps_.empty() && mirror_patterns_.empty()) return;
    // Reflection reads logical channels, even when an earlier pair wrote the same output.
    decltype(pose.variables) saved;
    const bool need_input = overlapping_clamps_ || (!clamps_.empty() && !mirror_patterns_.empty());
    if (need_input) saved = pose.variables;
    const auto& input = need_input ? saved : pose.variables;
    const auto mirrored = [&](const std::string& name) {
        return std::any_of(mirror_patterns_.begin(), mirror_patterns_.end(), [&](const std::string& pattern) {
            return name.find(pattern) != std::string::npos;
        });
    };
    if (!mirror_patterns_.empty())
        for (auto& [name, sample] : pose.variables)
            if (mirrored(name)) sample = -sample;
    auto value = [&](const std::string& key) {
        const auto it = input.find(key);
        return it == input.end() ? 0.f : it->second;
    };
    constexpr double half_pi = 1.57079632679489661923;
    for (const auto& clamp : clamps_) {
        float x = 2.f * ((value(clamp.x) - clamp.minimum) / clamp.span) - 1.f;
        float y = 2.f * ((value(clamp.y) - clamp.minimum) / clamp.span) - 1.f;
        if (x != 0 && y != 0) {
            if (clamp.type == 0) {
                const float ratio = std::abs(x / y);
                const float t = ratio > 1 ? 1 / ratio : ratio;
                const float inv = 1.f / std::sqrt(t * t + 1.f);
                x *= inv;
                y *= inv;
                const float r = std::sqrt(x * x + y * y);
                const float sine = r == 0.f ? static_cast<float>(half_pi)
                    : std::sin(static_cast<float>(r * half_pi)) / r;
                const float cosine = 1.f - std::cos(static_cast<float>(t * half_pi));
                const float factor = cosine * (sine - 1.f) + 1.f;
                x *= factor;
                y *= factor;
            } else if (std::sqrt(x * x + y * y) > 1.f) {
                const float angle = std::atan2(y, x);
                x = std::cos(angle);
                y = std::sin(angle);
            }
        }
        x = clamp.minimum + clamp.span * ((x + 1.f) * .5f);
        y = clamp.minimum + clamp.span * ((y + 1.f) * .5f);
        if (!std::isfinite(x) || !std::isfinite(y))
            throw PsbError(PsbErrorCode::invalid, "non-finite E-mote clamp result");
        pose.variables[clamp.x] = mirrored(clamp.x) ? -x : x;
        pose.variables[clamp.y] = y;
    }
}

std::uint32_t PlayerMetadata::countVariables() const { return static_cast<std::uint32_t>(variables_.size()); }
std::uint32_t PlayerMetadata::countMainTimelines() const { return static_cast<std::uint32_t>(main_.size()); }
std::uint32_t PlayerMetadata::countDiffTimelines() const { return static_cast<std::uint32_t>(diff_.size()); }
std::uint32_t PlayerMetadata::countCharaProfiles() const { return static_cast<std::uint32_t>(markers_.size()); }
std::optional<std::string> PlayerMetadata::getVariableLabelAt(std::uint32_t i) const {
    return i < variables_.size() ? variables_[i].label : std::string{};
}
std::uint32_t PlayerMetadata::countVariableFrameAt(std::uint32_t i) const {
    return i < variables_.size() ? static_cast<std::uint32_t>(variables_[i].frames.size()) : 0;
}
std::optional<std::string> PlayerMetadata::getVariableFrameLabelAt(std::uint32_t i, std::uint32_t f) const {
    return f < countVariableFrameAt(i) ? variables_[i].frames[f].label : std::string{};
}
float PlayerMetadata::getVariableFrameValueAt(std::uint32_t i, std::uint32_t f) const {
    return f < countVariableFrameAt(i) ? variables_[i].frames[f].value : 0.f;
}
std::optional<std::string> PlayerMetadata::getMainTimelineLabelAt(std::uint32_t i) const {
    return i < main_.size() ? main_[i] : std::string{};
}
std::optional<std::string> PlayerMetadata::getDiffTimelineLabelAt(std::uint32_t i) const {
    return i < diff_.size() ? diff_[i] : std::string{};
}
std::optional<std::string> PlayerMetadata::getCharaProfileLabelAt(std::uint32_t i) const {
    return i < markers_.size() ? markers_[i].label : std::string{};
}
float PlayerMetadata::getCharaProfile(const char* name, bool original_scale) const {
    if (!name) return 0;
    const auto marker = std::find_if(markers_.begin(), markers_.end(),
        [name](const Entry& e) { return e.label == name; });
    if (marker == markers_.end()) return 0;
    return original_scale && scale_ > 0 ? marker->value / scale_ : marker->value;
}
} // namespace serica::psb
