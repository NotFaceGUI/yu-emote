// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/images.hpp"
#include "serica/psb_gpu_frame.hpp"

namespace serica::psb {
inline constexpr unsigned mosaic_mode = 268;
inline constexpr unsigned blur_mode = 269;
inline constexpr unsigned maximum_spatial_passes = 4096;
inline constexpr bool spatial_mode(unsigned mode) {
    return mode == mosaic_mode || mode == blur_mode;
}

struct BlurKernel {
    unsigned padding;
    std::array<float, 3> offsets;
    // Center, then the weight for each side of each symmetric pair.
    std::array<float, 4> weights;
};
const BlurKernel& blur_kernel(unsigned index);
std::vector<SpatialPass> prepare_spatial_passes(unsigned mode, float parameter,
    std::array<float, 4> bounds, unsigned width, unsigned height);

class SpatialCapture {
public:
    SpatialCapture(const SpatialPass&, MutableRgbaPixels);
    void blend(unsigned char* pixel, unsigned x, unsigned y, double alpha) const;
private:
    std::array<float, 3> sample(float x, float y, bool linear) const;
    SpatialPass pass_;
    unsigned width_, height_;
    std::vector<unsigned char> rgba_;
};
} // namespace serica::psb
