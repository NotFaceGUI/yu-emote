// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/images.hpp"
#include "serica/psb_gpu_frame.hpp"
#include <cstdint>
#include <memory>
#include <optional>

namespace serica {
class EmotePlayer;
// The embedding supplies a real owning model/renderer implementation. No
// default renderer, model evaluation or successful unsupported operation is
// supplied here. A null player is an explicitly unloaded producer.
class EmoteSurfaceProducer {
public:
    virtual ~EmoteSurfaceProducer() = default;
    virtual EmotePlayer* player() noexcept = 0;
    virtual void set_framebuffer_size(std::uint32_t width, std::uint32_t height) = 0;
    virtual std::uint32_t clock_ms() = 0;
    virtual void progress(float frame_step) = 0;
    // Fully write these dense, top-left, straight RGBA8 rows. The view is
    // call-only: do not retain it, resize its storage or publish it elsewhere.
    // A GPU producer owns target binding/clear/draw/readback/restoration and
    // conversion from its native pixel representation. Its internal device
    // allocations remain subject to its own budgets, not SurfaceCache's.
    virtual void render_surface(MutableRgbaPixels destination) = 0;
    virtual std::optional<RgbaImage> render_surface_image(std::uint32_t width, std::uint32_t height) {
        (void)width;
        (void)height;
        return std::nullopt;
    }
    // Optional native frame description for an external GPU renderer. The
    // default producer has no plan; a PSB producer returns one for its current
    // display pose. The plan pins its model and atlases, so it stays valid
    // after later player or producer calls.
    virtual std::shared_ptr<const psb::GpuFramePlan> frame_plan(std::uint32_t width,
                                                                std::uint32_t height) {
        (void)width;
        (void)height;
        return nullptr;
    }
    // Return a genuinely independently owned producer/player. This is the
    // embedding's actual model clone, not Lua IEmotePlayer::clone's borrowed
    // return policy. It must not modify the original producer on failure.
    virtual std::unique_ptr<EmoteSurfaceProducer> clone() const = 0;
    // The Surface calls this only after its fresh output has been committed
    // and published. A producer may observe the completed immutable backing;
    // retained pixels continue to belong to the SurfaceCache.
    virtual void completed_frame(std::shared_ptr<const RgbaImage>) noexcept {}
    // After normal Display progress, the Surface offers its last acknowledged,
    // unedited backing. An empty candidate invalidates source-dependent caches.
    // Only an exact renderer-qualified frame may be reused; third-party
    // producers retain fresh rendering by default.
    virtual bool try_reuse_completed_frame(const std::shared_ptr<const RgbaImage>&) { return false; }
};

} // namespace serica
