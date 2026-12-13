// SPDX-License-Identifier: GPL-3.0-or-later
// Included inside `extern "C"` in serica_bridge.cpp.

SericaPlayerHandle* serica_player_create(const SericaModelHandle* model,
                                         char* error, size_t error_size) {
    if (!model || !model->model) {
        set_error(error, error_size, "null Serica model");
        return nullptr;
    }
    try {
        auto handle = std::make_unique<SericaPlayerHandle>();
        handle->model = model->model;
        handle->producer = serica::make_psb_surface_producer(
            handle->model, [] { return std::uint32_t{0}; });
        handle->producer->set_framebuffer_size(handle->width, handle->height);
        handle->player = handle->producer->player();
        if (!handle->player) throw std::runtime_error("Serica producer returned no player");
        handle->player->show();
        set_error(error, error_size, "");
        return handle.release();
    } catch (const std::exception& failure) {
        set_error(error, error_size, failure.what());
        return nullptr;
    } catch (...) {
        set_error(error, error_size, "unknown Serica player error");
        return nullptr;
    }
}

void serica_player_free(SericaPlayerHandle* player) {
    delete player;
}

void serica_player_set_canvas(SericaPlayerHandle* player, uint32_t width, uint32_t height) {
    if (!player || !player->producer || !width || !height) return;
    try {
        player->producer->set_framebuffer_size(width, height);
        player->width = width;
        player->height = height;
    } catch (...) {
    }
}

size_t serica_player_render_rgba(SericaPlayerHandle* player, uint32_t width, uint32_t height,
                                 uint8_t* out, size_t size, char* error, size_t error_size) {
    if (!player || !player->producer || !width || !height) {
        set_error(error, error_size, "invalid Serica player render");
        return 0;
    }
    const size_t required = std::size_t(width) * height * 4;
    if (!out || size < required) return required;
    try {
        if (player->width != width || player->height != height) {
            player->producer->set_framebuffer_size(width, height);
            player->width = width;
            player->height = height;
        }
        serica::MutableRgbaPixels pixels{out, size, std::size_t(width) * 4, width, height};
        player->producer->render_surface(pixels);
        set_error(error, error_size, "");
        return required;
    } catch (const std::exception& failure) {
        set_error(error, error_size, failure.what());
        return 0;
    } catch (...) {
        set_error(error, error_size, "unknown Serica render error");
        return 0;
    }
}

void serica_player_show(SericaPlayerHandle* player) {
    if (player && player->player) player->player->show();
}

void serica_player_hide(SericaPlayerHandle* player) {
    if (player && player->player) player->player->hide();
}

int serica_player_is_hidden(const SericaPlayerHandle* player) {
    return player && player->player && player->player->isHidden() ? 1 : 0;
}

void serica_player_play_timeline(SericaPlayerHandle* player, const char* label, uint32_t flags) {
    if (!player || !player->player || !label) return;
    try {
        player->player->playTimeline(label, flags);
    } catch (...) {
    }
}

void serica_player_stop_timeline(SericaPlayerHandle* player, const char* label) {
    if (!player || !player->player) return;
    try {
        player->player->stopTimeline(label ? label : "");
    } catch (...) {
    }
}

void serica_player_progress(SericaPlayerHandle* player, float frames) {
    if (!player || !player->player) return;
    try {
        player->player->progress(frames);
    } catch (...) {
    }
}

int serica_player_is_timeline_playing(const SericaPlayerHandle* player, const char* label) {
    return player && player->player && label && player->player->isTimelinePlaying(label) ? 1 : 0;
}

int serica_player_is_loop_timeline(const SericaPlayerHandle* player, const char* label) {
    return player && player->player && label && player->player->isLoopTimeline(label) ? 1 : 0;
}

float serica_player_timeline_total_frame_count(const SericaPlayerHandle* player, const char* label) {
    return player && player->player && label
               ? player->player->getTimelineTotalFrameCount(label)
               : 0.0f;
}

uint32_t serica_player_count_variables(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->countVariables() : 0;
}

const char* serica_player_variable_label_at(const SericaPlayerHandle* player, uint32_t index) {
    if (!player || !player->player) return "";
    const auto label = player->player->getVariableLabelAt(index);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

float serica_player_get_variable(const SericaPlayerHandle* player, const char* name) {
    return player && player->player && name ? player->player->getVariable(name) : 0.0f;
}

void serica_player_set_variable(SericaPlayerHandle* player, const char* name, float value,
                                float duration, float easing) {
    if (!player || !player->player || !name) return;
    try {
        player->player->setVariable(name, value, duration, easing);
    } catch (...) {
    }
}

uint32_t serica_player_count_main_timelines(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->countMainTimelines() : 0;
}

const char* serica_player_main_timeline_label_at(const SericaPlayerHandle* player, uint32_t index) {
    if (!player || !player->player) return "";
    const auto label = player->player->getMainTimelineLabelAt(index);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

uint32_t serica_player_count_diff_timelines(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->countDiffTimelines() : 0;
}

const char* serica_player_diff_timeline_label_at(const SericaPlayerHandle* player, uint32_t index) {
    if (!player || !player->player) return "";
    const auto label = player->player->getDiffTimelineLabelAt(index);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

void serica_player_set_coord(SericaPlayerHandle* player, float x, float y, float duration, float easing) {
    if (player && player->player) {
        try { player->player->setCoord(x, y, duration, easing); } catch (...) {}
    }
}

void serica_player_get_coord(const SericaPlayerHandle* player, float* x, float* y) {
    float local_x = 0.0f, local_y = 0.0f;
    if (player && player->player) player->player->getCoord(local_x, local_y);
    if (x) *x = local_x;
    if (y) *y = local_y;
}

void serica_player_set_scale(SericaPlayerHandle* player, float scale, float duration, float easing) {
    if (player && player->player) {
        try { player->player->setScale(scale, duration, easing); } catch (...) {}
    }
}

float serica_player_get_scale(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getScale() : 1.0f;
}

void serica_player_set_rot(SericaPlayerHandle* player, float radians, float duration, float easing) {
    if (player && player->player) {
        try { player->player->setRot(radians, duration, easing); } catch (...) {}
    }
}

float serica_player_get_rot(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getRot() : 0.0f;
}

void serica_player_set_color(SericaPlayerHandle* player, uint32_t rgba, float duration, float easing) {
    if (player && player->player) {
        try { player->player->setColor(rgba, duration, easing); } catch (...) {}
    }
}

uint32_t serica_player_get_color(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getColor() : 0;
}

void serica_player_set_grayscale(SericaPlayerHandle* player, float value, float duration, float easing) {
    if (player && player->player) {
        try { player->player->setGrayscale(value, duration, easing); } catch (...) {}
    }
}

float serica_player_get_grayscale(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getGrayscale() : 0.0f;
}

void serica_player_set_mesh_division_ratio(SericaPlayerHandle* player, float value) {
    if (player && player->player) {
        try { player->player->setMeshDivisionRatio(value); } catch (...) {}
    }
}

float serica_player_get_mesh_division_ratio(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getMeshDivisionRatio() : 1.0f;
}

void serica_player_set_hair_scale(SericaPlayerHandle* player, float value) {
    if (player && player->player) player->player->setHairScale(value);
}

float serica_player_get_hair_scale(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getHairScale() : 1.0f;
}

void serica_player_set_bust_scale(SericaPlayerHandle* player, float value) {
    if (player && player->player) player->player->setBustScale(value);
}

float serica_player_get_bust_scale(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getBustScale() : 1.0f;
}

void serica_player_set_parts_scale(SericaPlayerHandle* player, float value) {
    if (player && player->player) player->player->setPartsScale(value);
}

float serica_player_get_parts_scale(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getPartsScale() : 1.0f;
}

void serica_player_set_smoothing(SericaPlayerHandle* player, int enabled) {
    if (player && player->player) player->player->setSmoothing(enabled != 0);
}

int serica_player_get_smoothing(const SericaPlayerHandle* player) {
    return player && player->player && player->player->getSmoothing() ? 1 : 0;
}

void serica_player_set_queuing(SericaPlayerHandle* player, int enabled) {
    if (player && player->player) player->player->setQueuing(enabled != 0);
}

int serica_player_get_queuing(const SericaPlayerHandle* player) {
    return player && player->player && player->player->getQueuing() ? 1 : 0;
}

void serica_player_set_blink_enabled(SericaPlayerHandle* player, int enabled) {
    if (player && player->player) player->player->setBlinkEnabled(enabled != 0);
}

int serica_player_get_blink_enabled(const SericaPlayerHandle* player) {
    return player && player->player && player->player->getBlinkEnabled() ? 1 : 0;
}

void serica_player_set_outer_force(SericaPlayerHandle* player, const char* name, float x, float y,
                                   float duration, float easing) {
    if (player && player->player && name) {
        try { player->player->setOuterForce(name, x, y, duration, easing); } catch (...) {}
    }
}

void serica_player_get_outer_force(const SericaPlayerHandle* player, const char* name, float* x, float* y) {
    float local_x = 0.0f, local_y = 0.0f;
    if (player && player->player && name) player->player->getOuterForce(name, local_x, local_y);
    if (x) *x = local_x;
    if (y) *y = local_y;
}

void serica_player_start_wind(SericaPlayerHandle* player, float start, float goal, float speed,
                              float low, float high) {
    if (player && player->player) player->player->startWind(start, goal, speed, low, high);
}

void serica_player_stop_wind(SericaPlayerHandle* player) {
    if (player && player->player) player->player->stopWind();
}

uint32_t serica_player_get_suitable_clear_color(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getSuitableClearColor() : 0;
}

float serica_player_get_chara_height(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getCharaHeight() : 0.0f;
}

size_t serica_player_capture_state(const SericaPlayerHandle* player, char* out, size_t size) {
    if (!player || !player->player) return 0;
    try {
        const std::string state = serica::capture_psb_player(*player->player);
        if (out && size > state.size()) {
            std::memcpy(out, state.data(), state.size());
            out[state.size()] = '\\0';
        }
        return state.size();
    } catch (...) {
        return 0;
    }
}

int serica_player_restore_state(SericaPlayerHandle* player, const char* data, size_t size) {
    if (!player || !player->player || (!data && size)) return 0;
    try {
        serica::restore_psb_player(*player->player, std::string_view(data, size));
        return 1;
    } catch (...) {
        return 0;
    }
}

int serica_player_is_animating(const SericaPlayerHandle* player) {
    return player && player->player && player->player->isAnimating() ? 1 : 0;
}

int serica_player_is_modified(const SericaPlayerHandle* player) {
    return player && player->player && player->player->isModified() ? 1 : 0;
}

void serica_player_init_core(SericaPlayerHandle* player) {
    if (player && player->player) {
        try { player->player->initCore(); } catch (...) {}
    }
}

void serica_player_skip(SericaPlayerHandle* player) {
    if (player && player->player) {
        try { player->player->skip(); } catch (...) {}
    }
}

void serica_player_pass(SericaPlayerHandle* player) {
    if (player && player->player) {
        try { player->player->pass(); } catch (...) {}
    }
}

void serica_player_step(SericaPlayerHandle* player) {
    if (player && player->player) {
        try { player->player->step(); } catch (...) {}
    }
}

void serica_player_set_variable_diff(SericaPlayerHandle* player, const char* module,
                                     const char* name, float value, float duration, float easing) {
    if (player && player->player && module && name) {
        try { player->player->setVariableDiff(module, name, value, duration, easing); } catch (...) {}
    }
}

float serica_player_get_variable_diff(const SericaPlayerHandle* player, const char* module,
                                      const char* name) {
    return player && player->player && module && name
               ? player->player->getVariableDiff(module, name)
               : 0.0f;
}

uint32_t serica_player_count_variable_frames(const SericaPlayerHandle* player, uint32_t index) {
    return player && player->player ? player->player->countVariableFrameAt(index) : 0;
}

const char* serica_player_variable_frame_label_at(const SericaPlayerHandle* player,
                                                  uint32_t index, uint32_t frame) {
    if (!player || !player->player) return "";
    const auto label = player->player->getVariableFrameLabelAt(index, frame);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

float serica_player_variable_frame_value_at(const SericaPlayerHandle* player, uint32_t index,
                                            uint32_t frame) {
    return player && player->player
               ? player->player->getVariableFrameValueAt(index, frame)
               : 0.0f;
}

uint32_t serica_player_count_playing_timelines(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->countPlayingTimelines() : 0;
}

const char* serica_player_playing_timeline_label_at(const SericaPlayerHandle* player, uint32_t index) {
    if (!player || !player->player) return "";
    const auto label = player->player->getPlayingTimelineLabelAt(index);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

uint32_t serica_player_playing_timeline_flags_at(const SericaPlayerHandle* player, uint32_t index) {
    return player && player->player ? player->player->getPlayingTimelineFlagsAt(index) : 0;
}

void serica_player_set_timeline_blend_ratio(SericaPlayerHandle* player, const char* label,
                                            float ratio, float duration, float easing, int stop) {
    if (player && player->player && label) {
        try {
            player->player->setTimelineBlendRatio(label, ratio, duration, easing, stop != 0);
        } catch (...) {}
    }
}

float serica_player_get_timeline_blend_ratio(const SericaPlayerHandle* player, const char* label) {
    return player && player->player && label
               ? player->player->getTimelineBlendRatio(label)
               : 0.0f;
}

void serica_player_fade_in_timeline(SericaPlayerHandle* player, const char* label,
                                    float frames, float easing) {
    if (player && player->player && label) {
        try { player->player->fadeInTimeline(label, frames, easing); } catch (...) {}
    }
}

void serica_player_fade_out_timeline(SericaPlayerHandle* player, const char* label,
                                     float frames, float easing) {
    if (player && player->player && label) {
        try { player->player->fadeOutTimeline(label, frames, easing); } catch (...) {}
    }
}

void serica_player_set_color_timed(SericaPlayerHandle* player, uint32_t rgba, float duration,
                                   float easing) {
    if (player && player->player) {
        try { player->player->setColor(rgba, duration, easing); } catch (...) {}
    }
}

void serica_player_set_grayscale_timed(SericaPlayerHandle* player, float value, float duration,
                                       float easing) {
    if (player && player->player) {
        try { player->player->setGrayscale(value, duration, easing); } catch (...) {}
    }
}

void serica_player_set_outer_rot(SericaPlayerHandle* player, float radians, float duration,
                                 float easing) {
    if (player && player->player) {
        try { player->player->setOuterRot(radians, duration, easing); } catch (...) {}
    }
}

float serica_player_get_outer_rot(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getOuterRot() : 0.0f;
}

void serica_player_set_as_original_scale(SericaPlayerHandle* player, int enabled) {
    if (player && player->player) player->player->setAsOriginalScale(enabled != 0);
}

int serica_player_is_as_original_scale(const SericaPlayerHandle* player) {
    return player && player->player && player->player->isAsOriginalScale() ? 1 : 0;
}

float serica_player_get_state(const SericaPlayerHandle* player, const char* name) {
    return player && player->player && name ? player->player->getState(name) : 0.0f;
}

void serica_player_set_stereovision_enabled(SericaPlayerHandle* player, int enabled) {
    if (player && player->player) player->player->setStereovisionEnabled(enabled != 0);
}

int serica_player_get_stereovision_enabled(const SericaPlayerHandle* player) {
    return player && player->player && player->player->getStereovisionEnabled() ? 1 : 0;
}

void serica_player_set_stereovision_volume(SericaPlayerHandle* player, float value) {
    if (player && player->player) player->player->setStereovisionVolume(value);
}

float serica_player_get_stereovision_volume(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getStereovisionVolume() : 0.0f;
}

void serica_player_set_stereovision_parallax(SericaPlayerHandle* player, float value) {
    if (player && player->player) player->player->setStereovisionParallaxRatio(value);
}

float serica_player_get_stereovision_parallax(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getStereovisionParallaxRatio() : 0.0f;
}

void serica_player_set_stereovision_screen(SericaPlayerHandle* player, uint32_t screen) {
    if (player && player->player) player->player->setStereovisionRenderScreen(screen);
}

uint32_t serica_player_get_stereovision_screen(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->getStereovisionRenderScreen() : 0;
}

static const serica::psb::GpuMesh* plan_mesh_at(const SericaPlanHandle* plan,
                                                uint32_t index) noexcept {
    if (!plan || index >= plan->plan->meshes.size()) return nullptr;
    return &plan->plan->meshes[index];
}
static const serica::PsbTexture* plan_atlas_at(const SericaPlanHandle* plan,
                                               uint32_t index) noexcept {
    if (!plan || index >= plan->plan->atlases.size()) return nullptr;
    return plan->plan->atlases[index].get();
}

SericaPlanHandle* serica_player_prepare_plan(const SericaPlayerHandle* player,
                                             uint32_t width, uint32_t height,
                                             char* error, size_t error_size) {
    if (!player || !player->producer) {
        set_error(error, error_size, "null Serica producer");
        return nullptr;
    }
    try {
        auto source = player->producer->frame_plan(width, height);
        if (!source) {
            set_error(error, error_size, "Serica producer returned no frame plan");
            return nullptr;
        }
        auto handle = std::make_unique<SericaPlanHandle>();
        handle->plan = std::move(source);
        set_error(error, error_size, "");
        return handle.release();
    } catch (const std::exception& failure) {
        set_error(error, error_size, failure.what());
        return nullptr;
    } catch (...) {
        set_error(error, error_size, "unknown Serica frame-plan error");
        return nullptr;
    }
}

void serica_plan_free(SericaPlanHandle* plan) {
    delete plan;
}

uint32_t serica_plan_width(const SericaPlanHandle* plan) {
    return plan ? plan->plan->width : 0;
}

uint32_t serica_plan_height(const SericaPlanHandle* plan) {
    return plan ? plan->plan->height : 0;
}

uint32_t serica_plan_mask_count(const SericaPlanHandle* plan) {
    return plan ? plan->plan->mask_count : 0;
}

uint32_t serica_plan_clear_color(const SericaPlanHandle* plan) {
    if (!plan) return 0;
    const auto& c = plan->plan->clear;
    return (uint32_t(c[0]) << 24) | (uint32_t(c[1]) << 16) | (uint32_t(c[2]) << 8) |
           uint32_t(c[3]);
}

int serica_plan_smoothing(const SericaPlanHandle* plan) {
    return plan && plan->plan->smoothing ? 1 : 0;
}

uint32_t serica_plan_atlas_count(const SericaPlanHandle* plan) {
    return plan ? uint32_t(plan->plan->atlases.size()) : 0;
}

uint32_t serica_plan_atlas_width(const SericaPlanHandle* plan, uint32_t index) {
    const auto* atlas = plan_atlas_at(plan, index);
    return atlas ? atlas->width : 0;
}

uint32_t serica_plan_atlas_height(const SericaPlanHandle* plan, uint32_t index) {
    const auto* atlas = plan_atlas_at(plan, index);
    return atlas ? atlas->height : 0;
}

uint64_t serica_plan_atlas_identity(const SericaPlanHandle* plan, uint32_t index) {
    const auto* atlas = plan_atlas_at(plan, index);
    return atlas ? reinterpret_cast<uint64_t>(atlas) : 0;
}

size_t serica_plan_atlas_copy_rgba(const SericaPlanHandle* plan, uint32_t index,
                                   uint8_t* out, size_t size) {
    const auto* atlas = plan_atlas_at(plan, index);
    if (!atlas) return 0;
    const size_t required = std::size_t(atlas->width) * atlas->height * 4;
    if (!out || size < required) return required;
    if (!atlas->rgba.empty()) {
        std::memcpy(out, atlas->rgba.data(), required);
    } else if (!atlas->bc3.empty()) {
        const auto decoded = serica::decode_psb_bc3(atlas->width, atlas->height, atlas->bc3);
        std::memcpy(out, decoded.data(), required);
    } else {
        std::memset(out, 0, required);
    }
    return required;
}

uint32_t serica_plan_mesh_count(const SericaPlanHandle* plan) {
    return plan ? uint32_t(plan->plan->meshes.size()) : 0;
}

uint32_t serica_plan_mesh_atlas(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? item->atlas : 0;
}

uint32_t serica_plan_mesh_rect(const SericaPlanHandle* plan, uint32_t mesh, uint32_t component) {
    const auto* item = plan_mesh_at(plan, mesh);
    if (!item) return 0;
    switch (component) {
    case 0: return item->left;
    case 1: return item->top;
    case 2: return item->width;
    case 3: return item->height;
    default: return 0;
    }
}

uint32_t serica_plan_mesh_grid(const SericaPlanHandle* plan, uint32_t mesh, uint32_t axis) {
    const auto* item = plan_mesh_at(plan, mesh);
    if (!item) return 0;
    return axis == 0 ? item->grid.x : item->grid.y;
}

uint32_t serica_plan_mesh_blend_mode(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? item->blend_mode : 0;
}

float serica_plan_mesh_gain(const SericaPlanHandle* plan, uint32_t mesh, uint32_t channel) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item && channel < 4 ? float(item->gain[channel]) : 0.0f;
}

float serica_plan_mesh_grayscale(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? float(item->grayscale) : 0.0f;
}

float serica_plan_mesh_opacity(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? float(item->opacity) : 0.0f;
}

uint32_t serica_plan_mesh_clip_count(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? uint32_t(item->clips.size()) : 0;
}

uint32_t serica_plan_mesh_clip_at(const SericaPlanHandle* plan, uint32_t mesh, uint32_t index) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item && index < item->clips.size() ? item->clips[index] : 0;
}

uint32_t serica_plan_mesh_vertex_count(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? uint32_t(item->vertices.size()) : 0;
}

size_t serica_plan_mesh_copy_vertices(const SericaPlanHandle* plan, uint32_t mesh,
                                      double* out, size_t count) {
    const auto* item = plan_mesh_at(plan, mesh);
    if (!item) return 0;
    const size_t required = item->vertices.size();
    if (!out || count < required) return required;
    for (size_t i = 0; i < required; ++i) {
        const auto& vertex = item->vertices[i];
        out[i * 4 + 0] = vertex.x;
        out[i * 4 + 1] = vertex.y;
        out[i * 4 + 2] = vertex.u;
        out[i * 4 + 3] = vertex.v;
    }
    return required;
}

uint32_t serica_plan_mesh_color_count(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? uint32_t(item->vertex_colors.size()) : 0;
}

size_t serica_plan_mesh_copy_colors(const SericaPlanHandle* plan, uint32_t mesh,
                                    uint8_t* out, size_t size) {
    const auto* item = plan_mesh_at(plan, mesh);
    if (!item) return 0;
    const size_t required = item->vertex_colors.size() * 4;
    if (!out || size < required) return required;
    for (size_t i = 0; i < item->vertex_colors.size(); ++i)
        std::memcpy(out + i * 4, item->vertex_colors[i].data(), 4);
    return required;
}

uint32_t serica_plan_mesh_spatial_count(const SericaPlanHandle* plan, uint32_t mesh) {
    const auto* item = plan_mesh_at(plan, mesh);
    return item ? uint32_t(item->spatial_passes.size()) : 0;
}

int serica_plan_mesh_spatial_at(const SericaPlanHandle* plan, uint32_t mesh, uint32_t pass,
                                float* out, size_t count) {
    const auto* item = plan_mesh_at(plan, mesh);
    if (!item || pass >= item->spatial_passes.size() || !out || count < 16) return 0;
    const auto& source = item->spatial_passes[pass];
    std::memset(out, 0, count * sizeof(float));
    out[0] = float(source.left);
    out[1] = float(source.top);
    out[2] = float(source.right);
    out[3] = float(source.bottom);
    out[4] = source.mosaic_cell;
    out[5] = source.mosaic_phase[0];
    out[6] = source.mosaic_phase[1];
    float flags = 0;
    if (source.mosaic_corner) {
        flags += 1;
        if ((*source.mosaic_corner)[0]) flags += 2;
        if ((*source.mosaic_corner)[1]) flags += 4;
    }
    out[7] = flags;
    out[8] = float(source.blur_kernel);
    out[9] = source.vertical ? 1.0f : 0.0f;
    return 1;
}

uint32_t serica_plan_op_count(const SericaPlanHandle* plan) {
    return plan ? uint32_t(plan->plan->ops.size()) : 0;
}

uint32_t serica_plan_op_kind(const SericaPlanHandle* plan, uint32_t op) {
    if (!plan || op >= plan->plan->ops.size()) return 0;
    return uint32_t(plan->plan->ops[op].kind);
}

uint32_t serica_plan_op_mask(const SericaPlanHandle* plan, uint32_t op) {
    if (!plan || op >= plan->plan->ops.size()) return 0;
    return plan->plan->ops[op].mask;
}

uint32_t serica_plan_op_mesh(const SericaPlanHandle* plan, uint32_t op) {
    if (!plan || op >= plan->plan->ops.size()) return 0;
    return plan->plan->ops[op].mesh;
}

int serica_player_chara_profile_available(const SericaPlayerHandle* player) {
    return player && player->player && player->player->isCharaProfileAvailable() ? 1 : 0;
}

uint32_t serica_player_count_chara_profiles(const SericaPlayerHandle* player) {
    return player && player->player ? player->player->countCharaProfiles() : 0;
}

const char* serica_player_chara_profile_label_at(const SericaPlayerHandle* player, uint32_t index) {
    if (!player || !player->player) return "";
    const auto label = player->player->getCharaProfileLabelAt(index);
    if (!label) return "";
    const_cast<SericaPlayerHandle*>(player)->scratch = *label;
    return player->scratch.c_str();
}

float serica_player_get_chara_profile(const SericaPlayerHandle* player, const char* key) {
    return player && player->player && key ? player->player->getCharaProfile(key) : 0.0f;
}
