// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_blend.hpp"
#include "psb_spatial.hpp"
#include "serica/psb_document.hpp"
#include <algorithm>
#include <cmath>

namespace serica::psb {
namespace {
constexpr double byte_max = 255.0;

double mix_channel(unsigned mode, double d, double s, double dst_luma) noexcept {
    switch (mode) {
    case 0: return s;
    case 3: return d * s;
    case 4: return 1 - (1 - d) * (1 - s);
    case 256: return std::min(1.0, d + s);
    case 257: return std::max(0.0, d + s - 1);
    case 258: return d < 0.5 ? 2 * d * s : 1 - 2 * (1 - d) * (1 - s);
    case 259: return s < 0.5 ? 2 * d * s : 1 - 2 * (1 - d) * (1 - s);
    case 260: return std::pow(d, s > 0.5 ? 0.5 / s : 2 * (1 - s));
    case 261: return s < 1 ? std::min(1.0, d / (1 - s)) : 1;
    case 262: return s > 0 ? std::max(0.0, 1 - (1 - d) / s) : 0;
    case 263: return std::max(d, s);
    case 264: return std::min(d, s);
    case 265: return std::abs(d - s);
    case 266: return d + s - 2 * d * s;
    case 267: return dst_luma * s;
    }
    // Only prepared modes reach the renderer. Op 1/2 have their own alpha contract.
    std::terminate();
}

unsigned char to_byte(double value) noexcept {
    return static_cast<unsigned char>(std::lround(std::clamp(value, 0.0, 1.0) * byte_max));
}
} // namespace

std::uint32_t modulate_frame_color(std::uint32_t rgba, const std::array<float,4>& player_color) noexcept {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned shift = 24 - 8*i;
        const auto frame = (rgba >> shift) & 255u;
        const auto player = static_cast<unsigned>(std::clamp(player_color[i], 0.f, 255.f));
        const unsigned byte = i == 3 ? frame*player/255u : std::min(255u, frame*player >> 7);
        result |= byte << shift;
    }
    return result;
}
BlendStyle make_blend_style(unsigned mode, std::optional<std::uint32_t> frame_color,
                            const std::array<float, 4>& player_color, double layer_opacity) {
    const unsigned op = mode & ~0x10u;
    if (op > 4 && (op < 256 || op > blur_mode))
        throw PsbError(PsbErrorCode::unsupported, "unsupported E-mote pixel blend operation");
    for (const auto channel : player_color)
        if (!std::isfinite(channel))
            throw PsbError(PsbErrorCode::invalid, "non-finite E-mote player color");
    if (!std::isfinite(layer_opacity))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote layer opacity");
    BlendStyle style;
    style.mode = op;
    const bool doubled = (mode & 0x10u) != 0;
    const auto tint = frame_color.value_or(doubled ? 0x808080ffu : 0xffffffffu);
    if (!frame_color && player_color == std::array<float, 4>{128, 128, 128, 255}
        && layer_opacity == 1)
        return style;
    // FrameInfo combines the model and player RGB bytes with a seven-bit
    // shift. A colored half-scale shader normalizes the resulting byte then
    // doubles it. An untouched, opaque model uses the no-color path above.
    const auto packed = modulate_frame_color(tint, player_color);
    for (unsigned i = 0; i < 4; ++i)
        style.gain[i] = (doubled && i < 3 ? 2.0 : 1.0) * ((packed >> (24 - 8*i)) & 255u) / byte_max;
    return style;
}

double coverage_alpha(const BlendStyle& style, double texel_alpha, double opacity) noexcept {
    return std::clamp((texel_alpha / byte_max) * style.gain[3] * opacity, 0.0, 1.0);
}

template<class Channel>
void blend_sample(const BlendStyle& style, unsigned char* dst, const Channel* src,
                 double opacity) noexcept {
    const double sa = coverage_alpha(style, src[3], opacity);
    if (sa <= 0) return;
    const double da = dst[3] / byte_max;
    const double out_alpha = sa + da * (1 - sa);
    const double luma = style.mode == 267
        ? (0.298912 * dst[0] + 0.586611 * dst[1] + 0.114478 * dst[2]) / byte_max : 0;
    for (unsigned i = 0; i < 3; ++i) {
        const double gray=(0.298912*src[0]+0.586611*src[1]+0.114478*src[2]);
        const double sampled=src[i]+(gray-src[i])*style.grayscale;
        const double s = std::min(1.0, sampled / byte_max * style.gain[i]);
        const double d = dst[i] / byte_max;
        double out;
        if (style.mode == 1) {
            out = d + s * sa;
        } else if (style.mode == 2) {
            out = d - s * sa;
        } else if (style.mode == 0) {
            const double effective = (1 - da) * s + da * s;
            out = (sa * effective + da * (1 - sa) * d) / out_alpha;
        } else {
            out = (1 - sa) * d + sa * mix_channel(style.mode, d, s, luma);
        }
        dst[i] = to_byte(out);
    }
    if (style.mode == 0) dst[3] = to_byte(out_alpha);
}
void blend_texel(const BlendStyle& style, unsigned char* dst, const unsigned char* src,
                 double opacity) noexcept { blend_sample(style,dst,src,opacity); }
void blend_texel(const BlendStyle& style, unsigned char* dst, const double* src,
                 double opacity) noexcept { blend_sample(style,dst,src,opacity); }
} // namespace serica::psb
