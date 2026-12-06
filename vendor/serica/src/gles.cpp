// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/gles.hpp"
#include "psb_spatial.hpp"
#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace serica {
namespace {
#include "egl_support.inc"
#include "gles_texture_pool.inc"
#include "gles_pixel_rect.inc"
#include "gles_viewport.inc"
#include "psb_gles_renderer.inc"

// Each generation owns GL names from exactly one EGL context.
struct GlesGeneration {
    EGLDisplay display;
    EGLSurface scratch;
    EGLContext context;
    GLint max_texture = 0, units = 0;
    std::array<GLint, 2> viewport{};
    std::string version;
    std::shared_ptr<PsbGlesTargets> targets;
    std::shared_ptr<GlesTexturePool> owned_pool;
    std::shared_ptr<PsbGlesDevice> primary, backdrop;

    GlesGeneration(EGLDisplay d, EGLSurface s, EGLContext c, std::shared_ptr<PsbGlesTargets> pool)
        : display(d), scratch(s), context(c), targets(std::move(pool)) {
        if (d == EGL_NO_DISPLAY || s == EGL_NO_SURFACE || c == EGL_NO_CONTEXT)
            throw std::invalid_argument("Serica GLES requires a display, scratch surface and context");
        CurrentScope current(display);
        current.bind(scratch, context);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture);
        glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
        glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport.data());
        const auto* name = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        gl_check("query Serica GLES limits");
        if (!name || max_texture <= 0 || units < 4 || viewport[0] <= 0 || viewport[1] <= 0)
            throw std::runtime_error("insufficient Serica GLES device capabilities");
        version = name;
        if (!targets) {
            owned_pool = std::make_shared<GlesTexturePool>(d, s, c, std::make_shared<RendererToken>());
            targets = owned_pool;
        }
        current.finish();
    }

    std::shared_ptr<PsbGlesDevice> select(bool automatic) {
        auto& selected = !automatic && primary && primary->framebuffer_fetch ? backdrop : primary;
        if (selected) {
            if (!automatic && selected->use_pls)
                throw std::logic_error("this GLES context already selected coherent PSB pixel local storage");
            return selected;
        }
        CurrentScope current(display);
        current.bind(scratch, context);
        const auto make_device = [&] {
            return std::make_shared<PsbGlesDevice>(display, scratch, context, max_texture, viewport, units);
        };
        auto device = make_device();
        try {
            PsbCurrentTarget caller_state(static_cast<unsigned>(std::min(units, 32)));
            device->initialize(version.c_str(), automatic);
            if (device->framebuffer_fetch) {
                bool usable = false;
                try {
                    usable = device->verify_framebuffer_fetch();
                } catch (const PsbGlesContextLost&) { throw; }
                  catch (const EglFailure&) { throw; }
                  catch (const GlFailure& error) { if (error.code == GL_OUT_OF_MEMORY) throw; }
                  catch (const std::runtime_error&) { /* Optional shader or color target rejected. */ }
                if (!usable) {
                    device->release();
                    device = make_device();
                    device->initialize(version.c_str(), false);
                }
            }
            device->output_targets = targets;
            device->counters.backend = device->use_pls ? "gles_pls" :
                device->framebuffer_fetch ? "gles2_framebuffer_fetch" : "gles2_backdrop";
        } catch (const PsbGlesContextLost&) { throw; }
          catch (...) { device->release(); throw; }
        selected = std::move(device);
        current.finish();
        return selected;
    }

    ~GlesGeneration() noexcept {
        if (context == EGL_NO_CONTEXT) return;
        try {
            CurrentScope current(display);
            current.bind(scratch, context);
            if (owned_pool) owned_pool->evacuate_all_gl();
            if (primary) primary->release();
            if (backdrop) backdrop->release();
        } catch (...) { /* The EGL owner reclaims the remaining context objects. */ }
    }
};

class GlesSession final : public PsbGlesContext {
    const std::thread::id owner_ = std::this_thread::get_id();
    std::unique_ptr<GlesGeneration> generation_;
    std::array<std::shared_ptr<PsbGlesFrameService::DeviceSlot>, 2> slots_;
    std::optional<bool> first_;
    void require_owner() const {
        if (owner_ != std::this_thread::get_id())
            throw std::logic_error("Serica GLES requires its context owner thread");
    }
public:
    ~GlesSession() override { if (owner_ != std::this_thread::get_id()) std::terminate(); }
    void abandon() noexcept override {
        if (owner_ != std::this_thread::get_id()) std::terminate();
        if (!generation_) return;
        generation_->context = EGL_NO_CONTEXT;
        generation_.reset();
    }
    void restore(EGLDisplay d, EGLSurface s, EGLContext c, std::shared_ptr<PsbGlesTargets> targets) override {
        require_owner();
        if (generation_) throw std::logic_error("Serica GLES context is already active");
        auto next = std::make_unique<GlesGeneration>(d, s, c, std::move(targets));
        std::array<std::shared_ptr<PsbGlesDevice>, 2> replacements{};
        if (first_) {
            for (bool mode : {*first_, !*first_})
                if (slots_[mode]) replacements[mode] = next->select(mode);
        }
        generation_ = std::move(next);
        for (unsigned i = 0; i < slots_.size(); ++i)
            if (slots_[i]) *slots_[i] = replacements[i];
    }
    std::shared_ptr<PsbFrameRenderer> renderer(RenderLimits limits, bool mode) override {
        require_owner();
        if (!generation_) throw std::logic_error("Serica GLES context has retired");
        const auto selected = generation_->select(mode);
        auto& slot = slots_[mode];
        if (!slot) slot = std::make_shared<PsbGlesFrameService::DeviceSlot>(selected);
        if (!first_) first_ = mode;
        return std::make_shared<PsbGlesFrameService>(slot, limits);
    }
};
} // namespace

std::unique_ptr<PsbGlesContext> make_psb_gles_context(
    EGLDisplay d, EGLSurface s, EGLContext c, std::shared_ptr<PsbGlesTargets> targets) {
    auto session = std::make_unique<GlesSession>();
    session->restore(d, s, c, std::move(targets));
    return session;
}

std::shared_ptr<PsbFrameRenderer> make_psb_gles_renderer(
        EGLDisplay d, EGLSurface s, EGLContext c, PsbGlesOptions options) {
    struct Owner {
        std::unique_ptr<PsbGlesContext> session;
        std::shared_ptr<PsbFrameRenderer> service;
    };
    auto owner = std::make_shared<Owner>();
    owner->session = make_psb_gles_context(d, s, c, {});
    owner->service = owner->session->renderer(options.limits, options.allow_coherent_pls);
    return std::shared_ptr<PsbFrameRenderer>(owner, owner->service.get());
}
}
