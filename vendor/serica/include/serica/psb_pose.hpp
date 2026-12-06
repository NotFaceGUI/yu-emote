// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <map>
#include <string>

namespace serica::psb {
struct Pose {
    std::map<std::string, float, std::less<>> variables;
    float x = 0, y = 0, scale = 1, mesh_ratio = 1, rot = 0, grayscale = 0;
    std::array<float, 4> color{128, 128, 128, 255};
    bool smoothing = false;
};
} // namespace serica::psb
