// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_spatial.hpp"
#include "serica/psb_document.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace serica::psb {
const BlurKernel& blur_kernel(unsigned index) {
    // Rev3294 programs 14..18 use these weights with bilinear capture
    // samples. Padding is the corresponding capture extent in pixels.
    static constexpr std::array<BlurKernel, 5> kernels{{
        {1, {0.5f, 0, 0}, {0, 0.5f, 0, 0}},
        {2, {1.2f, 0, 0}, {0.375f, 0.3125f, 0, 0}},
        {2, {1.28571428571429f, 0, 0}, {0.32258064516129f, 0.338709677419355f, 0, 0}},
        {4, {1.38461538461538f, 3.23076923076923f, 0},
            {0.227027027027027f, 0.316216216216216f, 0.0702702702702703f, 0}},
        {6, {1.42105263157895f, 3.31578947368421f, 5.21052631578947f},
            {0.185714285714286f, 0.288701298701299f, 0.103636363636364f, 0.0148051948051948f}},
    }};
    return kernels.at(index);
}

std::vector<SpatialPass> prepare_spatial_passes(unsigned mode, float parameter,
        std::array<float, 4> bounds, unsigned width, unsigned height) {
    if (!std::isfinite(parameter) ||
        !std::all_of(bounds.begin(), bounds.end(), [](float v) { return std::isfinite(v); }))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote spatial filter");
    std::vector<SpatialPass> passes;
    if (bounds[0] >= bounds[2] || bounds[1] >= bounds[3] ||
        bounds[2] <= 0 || bounds[3] <= 0 || bounds[0] >= width || bounds[1] >= height)
        return passes;

    const auto rect = [&](const std::array<float, 4>& b) {
        constexpr float epsilon = 0x1p-13f;
        const auto bound = [](float v, unsigned limit) {
            return static_cast<unsigned>(std::clamp(v, 0.f, static_cast<float>(limit)));
        };
        return SpatialPass{bound(std::floor(b[0] + epsilon), width),
                           bound(std::floor(b[1] + epsilon), height),
                           bound(std::ceil(b[2] - epsilon), width),
                           bound(std::ceil(b[3] - epsilon), height)};
    };
    const auto append = [&](SpatialPass pass) {
        if (pass.left >= pass.right || pass.top >= pass.bottom) return;
        if (passes.size() == maximum_spatial_passes)
            throw PsbError(PsbErrorCode::limit, "E-mote spatial pass budget exceeded");
        passes.push_back(pass);
    };
    if (mode == mosaic_mode) {
        const auto inside = static_cast<float>(std::min(width, height));
        const float cell = parameter < 0 ? -parameter : std::ceil(inside / std::max(1.f, parameter));
        auto snapped = bounds;
        for (unsigned i = 0; i < 2; ++i) {
            snapped[i] = std::floor(bounds[i] / cell) * cell;
            snapped[i + 2] = std::ceil(bounds[i + 2] / cell) * cell;
        }
        if (!std::all_of(snapped.begin(), snapped.end(), [](float v) { return std::isfinite(v); }))
            throw PsbError(PsbErrorCode::invalid, "E-mote mosaic grid exceeds finite pixel bounds");
        auto pass = rect(snapped);
        pass.mosaic_cell = cell;
        const auto phase_offset = [&](unsigned axis, unsigned start) {
            const float edge = bounds[axis];
            return static_cast<float>(start) - edge - (edge < 0 ? parameter : 0.f);
        };
        const std::array offsets{phase_offset(0, pass.left), phase_offset(1, pass.top)};
        if (parameter == 0) {
            // Rev3294 divides the offsets by signed zero. Its nearest,
            // clamp-to-edge sampler chooses the high edge for +Inf and the
            // low edge for -Inf. Rev3294 on the reference GLES driver also
            // chooses the low edge for NaN. Use those texels explicitly
            // because the Bridge backdrop can be larger than the capture.
            const auto high_edge = [&](float offset) {
                return offset != 0 && std::signbit(offset) == std::signbit(parameter);
            };
            pass.mosaic_corner = {high_edge(offsets[0]), high_edge(offsets[1])};
        } else {
            pass.mosaic_phase = {offsets[0] / parameter, offsets[1] / parameter};
            if (!std::all_of(pass.mosaic_phase.begin(), pass.mosaic_phase.end(),
                             [](float v) { return std::isfinite(v); }))
                throw PsbError(PsbErrorCode::invalid, "E-mote mosaic grid exceeds finite pixel bounds");
        }
        append(pass);
        return passes;
    }

    const float radius = static_cast<float>(std::min(width, height)) * parameter + 0.5f;
    if (radius < 1.f) return passes;
    if (radius > static_cast<float>(maximum_spatial_passes / 2 * 9))
        throw PsbError(PsbErrorCode::limit, "E-mote blur radius exceeds spatial pass budget");
    unsigned remaining = static_cast<unsigned>(radius);
    constexpr std::array<unsigned, 5> steps{1, 2, 3, 6, 9};
    while (remaining) {
        const auto last = std::upper_bound(steps.begin(), steps.end(), remaining);
        const auto kernel = static_cast<unsigned>(last - steps.begin() - 1);
        const auto padding = static_cast<float>(blur_kernel(kernel).padding);
        auto horizontal = rect({bounds[0] - padding, bounds[1], bounds[2] + padding, bounds[3]});
        horizontal.blur_kernel = kernel;
        append(horizontal);
        auto vertical = rect({bounds[0], bounds[1] - padding, bounds[2], bounds[3] + padding});
        vertical.blur_kernel = kernel;
        vertical.vertical = true;
        append(vertical);
        remaining -= steps[kernel];
    }
    return passes;
}

SpatialCapture::SpatialCapture(const SpatialPass& pass, MutableRgbaPixels pixels)
    : pass_(pass), width_(pass.right - pass.left), height_(pass.bottom - pass.top),
      rgba_(std::size_t(width_) * height_ * 4) {
    const auto stride = std::size_t(width_) * 4;
    for (unsigned row = 0; row < height_; ++row) {
        const auto* src = pixels.data + (std::size_t(pass.top) + row) * pixels.row_bytes + 4 * pass.left;
        std::memcpy(rgba_.data() + std::size_t(row) * stride, src, stride);
    }
}

std::array<float, 3> SpatialCapture::sample(float x, float y, bool linear) const {
    const auto at = [&](unsigned col, unsigned row) {
        return rgba_.data() + 4 * (std::size_t(row) * width_ + col);
    };
    if (!linear) {
        const auto col = static_cast<unsigned>(std::clamp(x, 0.f, float(width_ - 1)));
        // Texture Y starts at the bottom. At an exact texel edge GL_NEAREST
        // selects in that direction before conversion to the stored row.
        const auto row = height_ - 1 - static_cast<unsigned>(std::clamp(float(height_) - y, 0.f, float(height_ - 1)));
        const auto* pixel = at(col, row);
        return {float(pixel[0]), float(pixel[1]), float(pixel[2])};
    }
    x = std::clamp(x - .5f, 0.f, float(width_ - 1));
    y = std::clamp(y - .5f, 0.f, float(height_ - 1));
    const auto x0 = static_cast<unsigned>(x), y0 = static_cast<unsigned>(y);
    const auto x1 = std::min(width_ - 1, x0 + 1), y1 = std::min(height_ - 1, y0 + 1);
    const auto* a = at(x0, y0);
    const auto* b = at(x1, y0);
    const auto* c = at(x0, y1);
    const auto* d = at(x1, y1);
    const auto fx = x - x0, fy = y - y0;
    std::array<float, 3> value{};
    for (unsigned i = 0; i < value.size(); ++i)
        value[i] = (a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + d[i] * fx) * fy;
    return value;
}

void SpatialCapture::blend(unsigned char* out, unsigned x, unsigned y, double alpha) const {
    if (alpha <= 0 || x < pass_.left || x >= pass_.right || y < pass_.top || y >= pass_.bottom) return;
    const float px = float(x - pass_.left) + .5f, py = float(y - pass_.top) + .5f;
    const bool mosaic = pass_.mosaic_cell != 0;
    const auto center = sample(px, py, !mosaic);
    std::array<float, 3> filtered{};
    if (const auto& corner = pass_.mosaic_corner) {
        const float x = (*corner)[0] ? float(width_) - .5f : .5f;
        const float y = (*corner)[1] ? .5f : float(height_) - .5f;
        filtered = sample(x, y, false);
    } else if (mosaic) {
        const float cell = pass_.mosaic_cell;
        const auto quantize = [&](float p, float phase) { return std::ceil(p / cell) * cell + phase; };
        filtered = sample(quantize(px, pass_.mosaic_phase[0]),
                          float(height_) - quantize(float(height_) - py, pass_.mosaic_phase[1]), false);
    } else {
        const auto& kernel = blur_kernel(pass_.blur_kernel);
        for (unsigned i = 0; i < filtered.size(); ++i) filtered[i] = center[i] * kernel.weights[0];
        for (unsigned t = 0; t < kernel.offsets.size() && kernel.weights[t + 1] != 0; ++t) {
            const float dx = pass_.vertical ? 0 : kernel.offsets[t];
            const float dy = pass_.vertical ? kernel.offsets[t] : 0;
            const auto a = sample(px + dx, py - dy, true), b = sample(px - dx, py + dy, true);
            for (unsigned i = 0; i < filtered.size(); ++i) {
                filtered[i] += a[i] * kernel.weights[t + 1];
                filtered[i] += b[i] * kernel.weights[t + 1];
            }
        }
    }
    for (unsigned i = 0; i < filtered.size(); ++i)
        out[i] = static_cast<unsigned char>(std::lround(std::clamp(
            center[i] * (1 - alpha) + filtered[i] * alpha, 0., 255.)));
}
} // namespace serica::psb
