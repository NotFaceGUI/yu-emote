// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_model.h"
#include "serica/psb_pose.hpp"

namespace serica::psb {
// Immutable reflection data shared by independent players of the same model.
class PlayerMetadata {
public:
    explicit PlayerMetadata(const PsbModel& model);
    void reflect_clamps(Pose& pose) const;
    std::uint32_t countVariables() const;
    std::optional<std::string> getVariableLabelAt(std::uint32_t index) const;
    std::uint32_t countVariableFrameAt(std::uint32_t index) const;
    std::optional<std::string> getVariableFrameLabelAt(std::uint32_t index, std::uint32_t frame) const;
    float getVariableFrameValueAt(std::uint32_t index, std::uint32_t frame) const;
    std::uint32_t countMainTimelines() const;
    std::uint32_t countDiffTimelines() const;
    std::optional<std::string> getMainTimelineLabelAt(std::uint32_t index) const;
    std::optional<std::string> getDiffTimelineLabelAt(std::uint32_t index) const;
    std::uint32_t getSuitableClearColor() const { return clear_color_; }
    bool isCharaProfileAvailable() const { return has_profile_; }
    float getCharaHeight() const { return height_; }
    std::uint32_t countCharaProfiles() const;
    std::optional<std::string> getCharaProfileLabelAt(std::uint32_t index) const;
    float getCharaProfile(const char* name, bool original_scale) const;
private:
    struct Clamp {
        std::string x, y;
        float minimum, span;
        int type;
    };
    std::vector<Clamp> clamps_;
    std::vector<std::string> mirror_patterns_;
    bool overlapping_clamps_ = false;
    struct Entry { std::string label; float value; };
    struct Variable { std::string label; std::vector<Entry> frames; };
    std::vector<Variable> variables_;
    std::vector<std::string> main_, diff_;
    std::vector<Entry> markers_;
    bool has_profile_ = false;
    float height_ = 0, scale_ = 1;
    std::uint32_t clear_color_ = 0;
};
} // namespace serica::psb
