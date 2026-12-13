// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal C ABI over the vendored Serica model layer.
#include "serica_bridge.h"

#include <serica/emote_player.hpp>
#include <serica/emote_surface_producer.hpp>
#include <serica/psb_model.h>
#include <serica/psb_player.hpp>

#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>

struct SericaModelHandle {
    std::shared_ptr<serica::PsbModel> model;
};

struct SericaPlayerHandle {
    std::shared_ptr<serica::PsbModel> model;
    std::unique_ptr<serica::EmoteSurfaceProducer> producer;
    serica::EmotePlayer* player = nullptr;
    uint32_t width = 800;
    uint32_t height = 1080;
    std::string scratch;
};

struct SericaPlanHandle {
    std::shared_ptr<const serica::psb::GpuFramePlan> plan;
};

namespace {

void set_error(char* out, size_t size, const std::string& text) noexcept {
    if (!out || size == 0) return;
    std::snprintf(out, size, "%s", text.c_str());
}

const serica::PsbTimeline* timeline_at(const SericaModelHandle* handle, uint32_t index) noexcept {
    if (!handle || !handle->model) return nullptr;
    const auto& timelines = handle->model->timelines;
    return index < timelines.size() ? &timelines[index] : nullptr;
}

const serica::PsbAtlas* atlas_at(const SericaModelHandle* handle, uint32_t index) noexcept {
    if (!handle || !handle->model) return nullptr;
    const auto& sources = handle->model->sources;
    auto it = sources.begin();
    while (it != sources.end() && index > 0) {
        ++it;
        --index;
    }
    return it == sources.end() ? nullptr : &it->second;
}

} // namespace

extern "C" {

SericaModelHandle* serica_model_load(const uint8_t* data, size_t size,
                                     const SericaLoadOptions* options,
                                     char* error, size_t error_size) {
    if (!data || size == 0) {
        set_error(error, error_size, "empty PSB input");
        return nullptr;
    }
    try {
        serica::PsbParseOptions parse;
        if (options) {
            parse.accept_mdf = options->accept_mdf != 0;
            if (options->has_seed) parse.crypt_seed = options->seed;
        }
        auto handle = std::make_unique<SericaModelHandle>();
        std::vector<std::uint8_t> bytes(data, data + size);
        handle->model = std::make_shared<serica::PsbModel>(serica::read_psb_model(bytes, parse));
        set_error(error, error_size, "");
        return handle.release();
    } catch (const std::exception& failure) {
        set_error(error, error_size, failure.what());
        return nullptr;
    } catch (...) {
        set_error(error, error_size, "unknown Serica model error");
        return nullptr;
    }
}

void serica_model_free(SericaModelHandle* model) {
    delete model;
}

SericaScreen serica_model_screen(const SericaModelHandle* model) {
    SericaScreen screen{};
    if (!model || !model->model) return screen;
    const auto& source = model->model->screen;
    screen.width = source.width;
    screen.height = source.height;
    screen.origin_x = source.origin_x;
    screen.origin_y = source.origin_y;
    return screen;
}

uint32_t serica_model_clear_color(const SericaModelHandle* model) {
    if (!model || !model->model) return 0;
    const auto& c = model->model->clear_color;
    return (uint32_t(c[0]) << 24) | (uint32_t(c[1]) << 16) | (uint32_t(c[2]) << 8) | uint32_t(c[3]);
}

const char* serica_model_base_motion(const SericaModelHandle* model) {
    return model && model->model ? model->model->base_motion.c_str() : "";
}

const char* serica_model_base_chara(const SericaModelHandle* model) {
    return model && model->model ? model->model->base_chara.c_str() : "";
}

uint32_t serica_model_timeline_count(const SericaModelHandle* model) {
    return model && model->model ? uint32_t(model->model->timelines.size()) : 0;
}

const char* serica_model_timeline_label(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline ? timeline->label.c_str() : "";
}

double serica_model_timeline_last_time(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline ? timeline->last_time : 0.0;
}

int serica_model_timeline_diff(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline ? timeline->diff : 0;
}

int serica_model_timeline_is_loop(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline && timeline->loop_begin >= 0 && timeline->loop_end > timeline->loop_begin;
}

double serica_model_timeline_loop_begin(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline ? timeline->loop_begin : -1.0;
}

double serica_model_timeline_loop_end(const SericaModelHandle* model, uint32_t index) {
    const auto* timeline = timeline_at(model, index);
    return timeline ? timeline->loop_end : -1.0;
}

uint32_t serica_model_atlas_count(const SericaModelHandle* model) {
    return model && model->model ? uint32_t(model->model->sources.size()) : 0;
}

const char* serica_model_atlas_name(const SericaModelHandle* model, uint32_t index) {
    if (!model || !model->model) return "";
    auto it = model->model->sources.begin();
    while (it != model->model->sources.end() && index > 0) {
        ++it;
        --index;
    }
    return it == model->model->sources.end() ? "" : it->first.c_str();
}

uint32_t serica_model_atlas_width(const SericaModelHandle* model, uint32_t index) {
    const auto* atlas = atlas_at(model, index);
    return atlas ? atlas->texture.width : 0;
}

uint32_t serica_model_atlas_height(const SericaModelHandle* model, uint32_t index) {
    const auto* atlas = atlas_at(model, index);
    return atlas ? atlas->texture.height : 0;
}

size_t serica_model_atlas_copy_rgba(const SericaModelHandle* model, uint32_t index,
                                    uint8_t* out, size_t size) {
    const auto* atlas = atlas_at(model, index);
    if (!atlas) return 0;
    try {
        const auto& texture = atlas->texture;
        const size_t required = std::size_t(texture.width) * texture.height * 4;
        if (!out || size < required) return required;
        if (!texture.bc3.empty()) {
            const auto decoded = serica::decode_psb_bc3(texture.width, texture.height, texture.bc3);
            std::memcpy(out, decoded.data(), required);
            return required;
        }
        if (texture.rgba.size() != required) return 0;
        std::memcpy(out, texture.rgba.data(), required);
        return required;
    } catch (...) {
        return 0;
    }
}

#include "serica_player.inc"

} // extern "C"
