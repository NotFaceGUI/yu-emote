// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace serica {
struct PsbModel;
struct PsbTexture;
namespace psb {
struct Pose;
struct GpuVertex {
    double x=0, y=0, u=0, v=0;
};
inline constexpr std::uint32_t max_mesh_divisions = 64;
struct MeshGrid {
    std::uint32_t x=0, y=0;
    std::size_t point_count() const noexcept {
        return (std::size_t(x) + 1) * (std::size_t(y) + 1);
    }
    bool operator!=(MeshGrid other) const noexcept { return x != other.x || y != other.y; }
};
struct SpatialPass {
    // Top-left capture rectangle, with exclusive right and bottom.
    unsigned left=0, top=0, right=0, bottom=0;
    float mosaic_cell=0;
    std::array<float, 2> mosaic_phase{};
    // A zero parameter collapses the pass to one captured texel. The axes
    // follow GL texture coordinates (left to right and bottom to top).
    std::optional<std::array<bool, 2>> mosaic_corner{};
    unsigned blur_kernel=0;
    bool vertical=false;
};
struct GpuMesh {
    std::uint32_t atlas=0, left=0, top=0, width=0, height=0;
    MeshGrid grid;
    // Row-major with (grid.x + 1) points per row. Each cell joins TR and BL.
    std::vector<GpuVertex> vertices;
    std::uint32_t blend_mode=0;
    std::array<double,4> gain{1,1,1,1};
    double grayscale=0, opacity=1;
    std::vector<std::uint32_t> clips;
    std::vector<SpatialPass> spatial_passes;
    // Modulated RGBA8 in mesh row order. An empty stream uses the uniform gain.
    std::vector<std::array<std::uint8_t,4>> vertex_colors;
};
struct GpuOp {
    enum class Kind { clear_mask, draw_mask, end_mask, draw_color };
    Kind kind;
    // Zero-based. clear_mask/end_mask ignore mesh; draw_color ignores mask.
    std::uint32_t mask, mesh;
};
struct GpuFramePlan {
    std::shared_ptr<const PsbModel> model;
    std::uint32_t width=0, height=0, mask_count=0;
    bool smoothing=false;
    std::array<std::uint8_t,4> clear{};
    // Aliased owners pin each referenced atlas in its original archive.
    std::vector<std::shared_ptr<const PsbTexture>> atlases;
    std::vector<GpuMesh> meshes;
    std::vector<GpuOp> ops;
    std::uint64_t coverage_work=0;
};
GpuFramePlan prepare_gpu_frame(std::shared_ptr<const PsbModel> model, const Pose& pose,
                               std::uint32_t width, std::uint32_t height);
} // namespace psb
} // namespace serica
