// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/images.hpp"
#include "serica/psb_gpu_frame.hpp"
#include "serica/psb_model.h"
#include "serica/psb_pose.hpp"
#include <map>

namespace serica::psb {
using VariableRanges = std::map<std::string, std::array<float, 2>, std::less<>>;
VariableRanges motion_variable_ranges(const PsbModel&, const Pose&);

// Stored across evaluations so sub-threshold shifts are measured against the
// last applied fraction where the native interpolation path keeps that value.
class MotionFrameState {
public:
    void evaluate(const PsbModel&, const Pose&, const Pose* previous, bool force);
    bool modified() const noexcept { return modified_; }
private:
    struct LayerSample {
        const PsbValue* layer;
        const PsbValue* first;
        const PsbValue* next;
        float fraction;
    };
    std::vector<LayerSample> samples_, next_samples_;
    bool ground_correction_ = false;
    bool modified_ = false;
};
// Evaluated attachment translations, without viewport, Player offset/scale or
// the physics controller's baseScale conversion.
using PointShapes = std::map<std::string, std::array<float, 2>, std::less<>>;
PointShapes point_shapes(const PsbModel& model, const Pose& pose);
void composite(const PsbModel& model, const Pose& pose, MutableRgbaPixels pixels);
// Reference entry point for byte-exact comparisons and unsupported CPU environments.
void composite_serial(const PsbModel& model, const Pose& pose, MutableRgbaPixels pixels);
} // namespace serica::psb
