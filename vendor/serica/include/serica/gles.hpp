// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "serica/motion.hpp"
#include "serica/psb_render_limits.hpp"
#include "serica/gles_context.hpp"

namespace serica {
struct PsbGlesOptions {
    RenderLimits limits{};
    bool allow_coherent_pls = true;
};

// Borrow EGL objects from the host. The renderer and all rendering calls are
// confined to the creating thread. Release it before destroying the EGL
// objects. Use a scratch surface and reserve its offscreen context state for
// rendering. Drawing to the current target restores its GL state.
std::shared_ptr<PsbFrameRenderer> make_psb_gles_renderer(
    EGLDisplay display, EGLSurface scratch, EGLContext context, PsbGlesOptions options = {});
}
