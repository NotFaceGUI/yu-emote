// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>

namespace serica {
struct RenderLimits {
    // Matches ImageLimits::max_dimension so every image the decoder admits can
    // be drawn. A backend still applies its own device limit (GL_MAX_TEXTURE_SIZE).
    unsigned max_dimension = 8192;
    std::size_t max_frame_bytes = 64 * 1024 * 1024;
    std::size_t max_commands = 4096;
    std::size_t max_textures = 256;
    std::size_t max_texture_bytes = 512 * 1024 * 1024;
};
} // namespace serica
