// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_frame_renderer.hpp"
#include <EGL/egl.h>

namespace serica {
struct RenderLimits;
// A target belongs to the currently bound EGL context. acquire() transfers a
// reusable bottom-up RGBA8 texture, or returns zero for a fresh allocation.
// adopt() takes ownership on entry, including when publication throws.
class PsbGlesTargets {
public:
    virtual ~PsbGlesTargets() = default;
    virtual unsigned acquire(unsigned width, unsigned height, bool pls, bool& validated) = 0;
    virtual std::shared_ptr<const GpuRgbaBacking> adopt(unsigned texture, unsigned width,
        unsigned height, bool pls, bool validated, std::shared_ptr<std::uint64_t> read_bytes) = 0;
};

class PsbGlesContextLost : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Thread-affine. Existing frame renderers survive abandon()/restore(). The
// host invalidates its output pool on loss and supplies a fresh pool on restore.
class PsbGlesContext {
public:
    virtual ~PsbGlesContext() = default;
    virtual std::shared_ptr<PsbFrameRenderer> renderer(RenderLimits, bool allow_fetch) = 0;
    virtual void abandon() noexcept = 0; // no GL calls on an invalid context
    virtual void restore(EGLDisplay, EGLSurface, EGLContext, std::shared_ptr<PsbGlesTargets>) = 0;
};

std::unique_ptr<PsbGlesContext> make_psb_gles_context(
    EGLDisplay, EGLSurface, EGLContext, std::shared_ptr<PsbGlesTargets> targets);

struct GlesRuntimeApiV1 { decltype(&make_psb_gles_context) make_context; };

} // namespace serica
