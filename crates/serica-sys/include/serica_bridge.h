/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef YU_EMOTE_SERICA_BRIDGE_H
#define YU_EMOTE_SERICA_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SericaModelHandle SericaModelHandle;

typedef struct SericaLoadOptions {
    uint32_t seed;
    uint8_t has_seed;
    uint8_t accept_mdf;
    uint8_t reserved[2];
} SericaLoadOptions;

typedef struct SericaScreen {
    uint32_t width;
    uint32_t height;
    double origin_x;
    double origin_y;
} SericaScreen;

/* Returns null on failure and writes a UTF-8 message into `error`. */
SericaModelHandle* serica_model_load(const uint8_t* data, size_t size,
                                     const SericaLoadOptions* options,
                                     char* error, size_t error_size);
void serica_model_free(SericaModelHandle* model);

SericaScreen serica_model_screen(const SericaModelHandle* model);
/* Packed 0xRRGGBBAA. */
uint32_t serica_model_clear_color(const SericaModelHandle* model);
const char* serica_model_base_motion(const SericaModelHandle* model);
const char* serica_model_base_chara(const SericaModelHandle* model);

uint32_t serica_model_timeline_count(const SericaModelHandle* model);
const char* serica_model_timeline_label(const SericaModelHandle* model, uint32_t index);
double serica_model_timeline_last_time(const SericaModelHandle* model, uint32_t index);
int serica_model_timeline_diff(const SericaModelHandle* model, uint32_t index);
int serica_model_timeline_is_loop(const SericaModelHandle* model, uint32_t index);
double serica_model_timeline_loop_begin(const SericaModelHandle* model, uint32_t index);
double serica_model_timeline_loop_end(const SericaModelHandle* model, uint32_t index);

uint32_t serica_model_atlas_count(const SericaModelHandle* model);
const char* serica_model_atlas_name(const SericaModelHandle* model, uint32_t index);
uint32_t serica_model_atlas_width(const SericaModelHandle* model, uint32_t index);
uint32_t serica_model_atlas_height(const SericaModelHandle* model, uint32_t index);
/* Returns the required byte count. Copies when `out` is non-null and large
 * enough. The data is straight RGBA8, top-left origin. */
size_t serica_model_atlas_copy_rgba(const SericaModelHandle* model, uint32_t index,
                                    uint8_t* out, size_t size);


typedef struct SericaPlayerHandle SericaPlayerHandle;

SericaPlayerHandle* serica_player_create(const SericaModelHandle* model,
                                         char* error, size_t error_size);
void serica_player_free(SericaPlayerHandle* player);
void serica_player_set_canvas(SericaPlayerHandle* player, uint32_t width, uint32_t height);
/* Returns the required byte count (width*height*4). Copies when out is large
 * enough. */
size_t serica_player_render_rgba(SericaPlayerHandle* player, uint32_t width, uint32_t height,
                                 uint8_t* out, size_t size, char* error, size_t error_size);

void serica_player_show(SericaPlayerHandle* player);
void serica_player_hide(SericaPlayerHandle* player);
int serica_player_is_hidden(const SericaPlayerHandle* player);

void serica_player_play_timeline(SericaPlayerHandle* player, const char* label, uint32_t flags);
void serica_player_stop_timeline(SericaPlayerHandle* player, const char* label);
void serica_player_progress(SericaPlayerHandle* player, float frames);
int serica_player_is_timeline_playing(const SericaPlayerHandle* player, const char* label);
int serica_player_is_loop_timeline(const SericaPlayerHandle* player, const char* label);
float serica_player_timeline_total_frame_count(const SericaPlayerHandle* player, const char* label);

uint32_t serica_player_count_variables(const SericaPlayerHandle* player);
const char* serica_player_variable_label_at(const SericaPlayerHandle* player, uint32_t index);
float serica_player_get_variable(const SericaPlayerHandle* player, const char* name);
void serica_player_set_variable(SericaPlayerHandle* player, const char* name, float value,
                                float duration, float easing);

uint32_t serica_player_count_main_timelines(const SericaPlayerHandle* player);
const char* serica_player_main_timeline_label_at(const SericaPlayerHandle* player, uint32_t index);
uint32_t serica_player_count_diff_timelines(const SericaPlayerHandle* player);
const char* serica_player_diff_timeline_label_at(const SericaPlayerHandle* player, uint32_t index);

void serica_player_set_coord(SericaPlayerHandle* player, float x, float y, float duration, float easing);
void serica_player_get_coord(const SericaPlayerHandle* player, float* x, float* y);
void serica_player_set_scale(SericaPlayerHandle* player, float scale, float duration, float easing);
float serica_player_get_scale(const SericaPlayerHandle* player);
void serica_player_set_rot(SericaPlayerHandle* player, float radians, float duration, float easing);
float serica_player_get_rot(const SericaPlayerHandle* player);
void serica_player_set_color(SericaPlayerHandle* player, uint32_t rgba, float duration, float easing);
uint32_t serica_player_get_color(const SericaPlayerHandle* player);
void serica_player_set_grayscale(SericaPlayerHandle* player, float value, float duration, float easing);
float serica_player_get_grayscale(const SericaPlayerHandle* player);

void serica_player_set_mesh_division_ratio(SericaPlayerHandle* player, float value);
float serica_player_get_mesh_division_ratio(const SericaPlayerHandle* player);
void serica_player_set_hair_scale(SericaPlayerHandle* player, float value);
float serica_player_get_hair_scale(const SericaPlayerHandle* player);
void serica_player_set_bust_scale(SericaPlayerHandle* player, float value);
float serica_player_get_bust_scale(const SericaPlayerHandle* player);
void serica_player_set_parts_scale(SericaPlayerHandle* player, float value);
float serica_player_get_parts_scale(const SericaPlayerHandle* player);

void serica_player_set_smoothing(SericaPlayerHandle* player, int enabled);
int serica_player_get_smoothing(const SericaPlayerHandle* player);
void serica_player_set_queuing(SericaPlayerHandle* player, int enabled);
int serica_player_get_queuing(const SericaPlayerHandle* player);
void serica_player_set_blink_enabled(SericaPlayerHandle* player, int enabled);
int serica_player_get_blink_enabled(const SericaPlayerHandle* player);
void serica_player_set_outer_force(SericaPlayerHandle* player, const char* name, float x, float y,
                                   float duration, float easing);
void serica_player_get_outer_force(const SericaPlayerHandle* player, const char* name, float* x, float* y);
void serica_player_start_wind(SericaPlayerHandle* player, float start, float goal, float speed,
                              float low, float high);
void serica_player_stop_wind(SericaPlayerHandle* player);
uint32_t serica_player_get_suitable_clear_color(const SericaPlayerHandle* player);
float serica_player_get_chara_height(const SericaPlayerHandle* player);

/* Writes into the caller's buffer. Returns required length (without NUL). */
size_t serica_player_capture_state(const SericaPlayerHandle* player, char* out, size_t size);
int serica_player_restore_state(SericaPlayerHandle* player, const char* data, size_t size);

int serica_player_is_animating(const SericaPlayerHandle* player);
int serica_player_is_modified(const SericaPlayerHandle* player);
void serica_player_init_core(SericaPlayerHandle* player);
void serica_player_skip(SericaPlayerHandle* player);
void serica_player_pass(SericaPlayerHandle* player);
void serica_player_step(SericaPlayerHandle* player);

void serica_player_set_variable_diff(SericaPlayerHandle* player, const char* module,
                                     const char* name, float value, float duration, float easing);
float serica_player_get_variable_diff(const SericaPlayerHandle* player, const char* module,
                                      const char* name);
uint32_t serica_player_count_variable_frames(const SericaPlayerHandle* player, uint32_t index);
const char* serica_player_variable_frame_label_at(const SericaPlayerHandle* player,
                                                  uint32_t index, uint32_t frame);
float serica_player_variable_frame_value_at(const SericaPlayerHandle* player, uint32_t index,
                                            uint32_t frame);

uint32_t serica_player_count_playing_timelines(const SericaPlayerHandle* player);
const char* serica_player_playing_timeline_label_at(const SericaPlayerHandle* player, uint32_t index);
uint32_t serica_player_playing_timeline_flags_at(const SericaPlayerHandle* player, uint32_t index);
void serica_player_set_timeline_blend_ratio(SericaPlayerHandle* player, const char* label,
                                            float ratio, float duration, float easing, int stop);
float serica_player_get_timeline_blend_ratio(const SericaPlayerHandle* player, const char* label);
void serica_player_fade_in_timeline(SericaPlayerHandle* player, const char* label,
                                    float frames, float easing);
void serica_player_fade_out_timeline(SericaPlayerHandle* player, const char* label,
                                     float frames, float easing);

void serica_player_set_color_timed(SericaPlayerHandle* player, uint32_t rgba, float duration,
                                   float easing);
void serica_player_set_grayscale_timed(SericaPlayerHandle* player, float value, float duration,
                                       float easing);
void serica_player_set_outer_rot(SericaPlayerHandle* player, float radians, float duration,
                                 float easing);
float serica_player_get_outer_rot(const SericaPlayerHandle* player);
void serica_player_set_as_original_scale(SericaPlayerHandle* player, int enabled);
int serica_player_is_as_original_scale(const SericaPlayerHandle* player);
float serica_player_get_state(const SericaPlayerHandle* player, const char* name);

void serica_player_set_stereovision_enabled(SericaPlayerHandle* player, int enabled);
int serica_player_get_stereovision_enabled(const SericaPlayerHandle* player);
void serica_player_set_stereovision_volume(SericaPlayerHandle* player, float value);
float serica_player_get_stereovision_volume(const SericaPlayerHandle* player);
void serica_player_set_stereovision_parallax(SericaPlayerHandle* player, float value);
float serica_player_get_stereovision_parallax(const SericaPlayerHandle* player);
void serica_player_set_stereovision_screen(SericaPlayerHandle* player, uint32_t screen);
uint32_t serica_player_get_stereovision_screen(const SericaPlayerHandle* player);

/* Native frame plan for an external GPU renderer. The plan pins its model and
 * atlas owners; it remains valid after later player calls until freed. */
typedef struct SericaPlanHandle SericaPlanHandle;

SericaPlanHandle* serica_player_prepare_plan(const SericaPlayerHandle* player,
                                             uint32_t width, uint32_t height,
                                             char* error, size_t error_size);
void serica_plan_free(SericaPlanHandle* plan);
uint32_t serica_plan_width(const SericaPlanHandle* plan);
uint32_t serica_plan_height(const SericaPlanHandle* plan);
uint32_t serica_plan_mask_count(const SericaPlanHandle* plan);
/* Packed 0xRRGGBBAA. */
uint32_t serica_plan_clear_color(const SericaPlanHandle* plan);
int serica_plan_smoothing(const SericaPlanHandle* plan);

uint32_t serica_plan_atlas_count(const SericaPlanHandle* plan);
uint32_t serica_plan_atlas_width(const SericaPlanHandle* plan, uint32_t index);
uint32_t serica_plan_atlas_height(const SericaPlanHandle* plan, uint32_t index);
uint64_t serica_plan_atlas_identity(const SericaPlanHandle* plan, uint32_t index);
size_t serica_plan_atlas_copy_rgba(const SericaPlanHandle* plan, uint32_t index,
                                   uint8_t* out, size_t size);

uint32_t serica_plan_mesh_count(const SericaPlanHandle* plan);
uint32_t serica_plan_mesh_atlas(const SericaPlanHandle* plan, uint32_t mesh);
/* 0=left, 1=top, 2=width, 3=height. */
uint32_t serica_plan_mesh_rect(const SericaPlanHandle* plan, uint32_t mesh, uint32_t component);
uint32_t serica_plan_mesh_grid(const SericaPlanHandle* plan, uint32_t mesh, uint32_t axis);
uint32_t serica_plan_mesh_blend_mode(const SericaPlanHandle* plan, uint32_t mesh);
float serica_plan_mesh_gain(const SericaPlanHandle* plan, uint32_t mesh, uint32_t channel);
float serica_plan_mesh_grayscale(const SericaPlanHandle* plan, uint32_t mesh);
float serica_plan_mesh_opacity(const SericaPlanHandle* plan, uint32_t mesh);
uint32_t serica_plan_mesh_clip_count(const SericaPlanHandle* plan, uint32_t mesh);
uint32_t serica_plan_mesh_clip_at(const SericaPlanHandle* plan, uint32_t mesh, uint32_t index);
uint32_t serica_plan_mesh_vertex_count(const SericaPlanHandle* plan, uint32_t mesh);
/* Copies vertices as {x,y,u,v} f64 pairs; returns the required vertex count. */
size_t serica_plan_mesh_copy_vertices(const SericaPlanHandle* plan, uint32_t mesh,
                                      double* out, size_t count);
uint32_t serica_plan_mesh_color_count(const SericaPlanHandle* plan, uint32_t mesh);
/* Copies RGBA8 corner colors; returns the required byte count. */
size_t serica_plan_mesh_copy_colors(const SericaPlanHandle* plan, uint32_t mesh,
                                    uint8_t* out, size_t size);
uint32_t serica_plan_mesh_spatial_count(const SericaPlanHandle* plan, uint32_t mesh);
/* Copies one spatial pass into 16 f32 slots: left, top, right, bottom,
 * mosaic_cell, phase_x, phase_y, mosaic flags + blur kernel/vertical flags,
 * with the remaining slots zero. */
int serica_plan_mesh_spatial_at(const SericaPlanHandle* plan, uint32_t mesh, uint32_t pass,
                                float* out, size_t count);

uint32_t serica_plan_op_count(const SericaPlanHandle* plan);
uint32_t serica_plan_op_kind(const SericaPlanHandle* plan, uint32_t op);
uint32_t serica_plan_op_mask(const SericaPlanHandle* plan, uint32_t op);
uint32_t serica_plan_op_mesh(const SericaPlanHandle* plan, uint32_t op);

int serica_player_chara_profile_available(const SericaPlayerHandle* player);
uint32_t serica_player_count_chara_profiles(const SericaPlayerHandle* player);
const char* serica_player_chara_profile_label_at(const SericaPlayerHandle* player, uint32_t index);
float serica_player_get_chara_profile(const SericaPlayerHandle* player, const char* key);

#ifdef __cplusplus
}
#endif

#endif
