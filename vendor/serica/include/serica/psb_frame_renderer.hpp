// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/images.hpp"
#include "serica/psb_gpu_frame.hpp"
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace serica {
struct PsbGpuStats {
    std::string backend;
    std::uint64_t frames=0, draws=0, triangles=0;
    std::uint64_t atlas_uploads=0, atlas_upload_bytes=0, readback_bytes=0;
    std::uint64_t vertex_uploads=0, vertex_upload_bytes=0;
    std::uint64_t framebuffer_reuses=0, resident_bytes=0;
    double last_prepare_ms=0, last_draw_ms=0, last_readback_ms=0;
};
// Optional, thread-affine service. Its context must outlive all rendering calls.
// A selected renderer's errors propagate; they never silently select CPU raster.
class PsbFrameRenderer {
public:
    virtual ~PsbFrameRenderer() = default;
    // A service that opts in materializes BC3 only when it needs the atlas.
    virtual bool accepts_bc3_atlases() const noexcept { return false; }
    virtual void render(const psb::GpuFramePlan&, MutableRgbaPixels) = 0;
    virtual std::optional<RgbaImage> render_image(const psb::GpuFramePlan&) { return std::nullopt; }
    // Draw the evaluated pose onto the embedding's current color target.
    // This consumes neither the Player's clock nor its surface publication.
    virtual bool supports_current_target() const noexcept { return false; }
    virtual void render_current(const std::shared_ptr<const PsbModel>&, const psb::Pose&) {
        throw std::logic_error("E-mote renderer has no current color target");
    }
    virtual PsbGpuStats stats() const = 0;
};
} // namespace serica
