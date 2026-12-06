// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>

namespace serica::psb {
// Prepared once per drawable. Gains use the packed RGBA channel order.
struct BlendStyle {
    unsigned mode = 0;
    double grayscale = 0;
    std::array<double, 4> gain{1, 1, 1, 1};
};

std::uint32_t modulate_frame_color(std::uint32_t rgba, const std::array<float,4>& player_color) noexcept;
BlendStyle make_blend_style(unsigned mode, std::optional<std::uint32_t> frame_color,
                            const std::array<float, 4>& player_color, double layer_opacity);
double coverage_alpha(const BlendStyle& style, double texel_alpha, double opacity) noexcept;
void blend_texel(const BlendStyle& style, unsigned char* dst, const unsigned char* src,
                 double opacity) noexcept;
// Fractional byte channels preserve bilinear precision until destination storage.
void blend_texel(const BlendStyle& style, unsigned char* dst, const double* src,
                 double opacity) noexcept;
} // namespace serica::psb
