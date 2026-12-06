// SPDX-License-Identifier: GPL-3.0-or-later
//! Safe player wrapper over the Serica C ABI.

use crate::{copy_string, last_error, Error, Model, SericaModelHandle};
use std::ffi::CString;
use std::fmt;
use std::os::raw::{c_char, c_int};
use std::ptr;

#[repr(C)]
pub struct SericaPlayerHandle {
    _private: [u8; 0],
}

extern "C" {
    fn serica_player_create(
        model: *const SericaModelHandle,
        error: *mut c_char,
        error_size: usize,
    ) -> *mut SericaPlayerHandle;
    fn serica_player_free(player: *mut SericaPlayerHandle);
    fn serica_player_set_canvas(player: *mut SericaPlayerHandle, width: u32, height: u32);
    fn serica_player_render_rgba(
        player: *mut SericaPlayerHandle,
        width: u32,
        height: u32,
        out: *mut u8,
        size: usize,
        error: *mut c_char,
        error_size: usize,
    ) -> usize;
    fn serica_player_show(player: *mut SericaPlayerHandle);
    fn serica_player_hide(player: *mut SericaPlayerHandle);
    fn serica_player_is_hidden(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_play_timeline(
        player: *mut SericaPlayerHandle,
        label: *const c_char,
        flags: u32,
    );
    fn serica_player_stop_timeline(player: *mut SericaPlayerHandle, label: *const c_char);
    fn serica_player_progress(player: *mut SericaPlayerHandle, frames: f32);
    fn serica_player_is_timeline_playing(
        player: *const SericaPlayerHandle,
        label: *const c_char,
    ) -> c_int;
    fn serica_player_is_loop_timeline(
        player: *const SericaPlayerHandle,
        label: *const c_char,
    ) -> c_int;
    fn serica_player_timeline_total_frame_count(
        player: *const SericaPlayerHandle,
        label: *const c_char,
    ) -> f32;
    fn serica_player_count_variables(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_variable_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> *const c_char;
    fn serica_player_get_variable(player: *const SericaPlayerHandle, name: *const c_char) -> f32;
    fn serica_player_set_variable(
        player: *mut SericaPlayerHandle,
        name: *const c_char,
        value: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_count_main_timelines(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_main_timeline_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> *const c_char;
    fn serica_player_count_diff_timelines(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_diff_timeline_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> *const c_char;
    fn serica_player_set_coord(
        player: *mut SericaPlayerHandle,
        x: f32,
        y: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_coord(player: *const SericaPlayerHandle, x: *mut f32, y: *mut f32);
    fn serica_player_set_scale(
        player: *mut SericaPlayerHandle,
        scale: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_scale(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_rot(
        player: *mut SericaPlayerHandle,
        radians: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_rot(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_color(
        player: *mut SericaPlayerHandle,
        rgba: u32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_color(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_set_grayscale(
        player: *mut SericaPlayerHandle,
        value: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_grayscale(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_mesh_division_ratio(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_mesh_division_ratio(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_hair_scale(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_hair_scale(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_bust_scale(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_bust_scale(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_parts_scale(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_parts_scale(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_smoothing(player: *mut SericaPlayerHandle, enabled: c_int);
    fn serica_player_get_smoothing(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_set_queuing(player: *mut SericaPlayerHandle, enabled: c_int);
    fn serica_player_get_queuing(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_set_blink_enabled(player: *mut SericaPlayerHandle, enabled: c_int);
    fn serica_player_get_blink_enabled(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_set_outer_force(
        player: *mut SericaPlayerHandle,
        name: *const c_char,
        x: f32,
        y: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_outer_force(
        player: *const SericaPlayerHandle,
        name: *const c_char,
        x: *mut f32,
        y: *mut f32,
    );
    fn serica_player_start_wind(
        player: *mut SericaPlayerHandle,
        start: f32,
        goal: f32,
        speed: f32,
        low: f32,
        high: f32,
    );
    fn serica_player_stop_wind(player: *mut SericaPlayerHandle);
    fn serica_player_get_suitable_clear_color(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_get_chara_height(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_capture_state(
        player: *const SericaPlayerHandle,
        out: *mut c_char,
        size: usize,
    ) -> usize;
}

extern "C" {
    fn serica_player_restore_state(
        player: *mut SericaPlayerHandle,
        data: *const c_char,
        size: usize,
    ) -> c_int;
    fn serica_player_is_animating(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_is_modified(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_init_core(player: *mut SericaPlayerHandle);
    fn serica_player_skip(player: *mut SericaPlayerHandle);
    fn serica_player_pass(player: *mut SericaPlayerHandle);
    fn serica_player_step(player: *mut SericaPlayerHandle);
    fn serica_player_set_variable_diff(
        player: *mut SericaPlayerHandle,
        module: *const c_char,
        name: *const c_char,
        value: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_variable_diff(
        player: *const SericaPlayerHandle,
        module: *const c_char,
        name: *const c_char,
    ) -> f32;
    fn serica_player_count_variable_frames(player: *const SericaPlayerHandle, index: u32) -> u32;
    fn serica_player_variable_frame_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
        frame: u32,
    ) -> *const c_char;
    fn serica_player_variable_frame_value_at(
        player: *const SericaPlayerHandle,
        index: u32,
        frame: u32,
    ) -> f32;
    fn serica_player_count_playing_timelines(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_playing_timeline_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> *const c_char;
    fn serica_player_playing_timeline_flags_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> u32;
    fn serica_player_set_timeline_blend_ratio(
        player: *mut SericaPlayerHandle,
        label: *const c_char,
        ratio: f32,
        duration: f32,
        easing: f32,
        stop: c_int,
    );
    fn serica_player_get_timeline_blend_ratio(
        player: *const SericaPlayerHandle,
        label: *const c_char,
    ) -> f32;
    fn serica_player_fade_in_timeline(
        player: *mut SericaPlayerHandle,
        label: *const c_char,
        frames: f32,
        easing: f32,
    );
    fn serica_player_fade_out_timeline(
        player: *mut SericaPlayerHandle,
        label: *const c_char,
        frames: f32,
        easing: f32,
    );
    fn serica_player_set_color_timed(
        player: *mut SericaPlayerHandle,
        rgba: u32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_set_grayscale_timed(
        player: *mut SericaPlayerHandle,
        value: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_set_outer_rot(
        player: *mut SericaPlayerHandle,
        radians: f32,
        duration: f32,
        easing: f32,
    );
    fn serica_player_get_outer_rot(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_as_original_scale(player: *mut SericaPlayerHandle, enabled: c_int);
    fn serica_player_is_as_original_scale(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_get_state(player: *const SericaPlayerHandle, name: *const c_char) -> f32;
    fn serica_player_set_stereovision_enabled(player: *mut SericaPlayerHandle, enabled: c_int);
    fn serica_player_get_stereovision_enabled(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_set_stereovision_volume(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_stereovision_volume(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_stereovision_parallax(player: *mut SericaPlayerHandle, value: f32);
    fn serica_player_get_stereovision_parallax(player: *const SericaPlayerHandle) -> f32;
    fn serica_player_set_stereovision_screen(player: *mut SericaPlayerHandle, screen: u32);
    fn serica_player_get_stereovision_screen(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_chara_profile_available(player: *const SericaPlayerHandle) -> c_int;
    fn serica_player_count_chara_profiles(player: *const SericaPlayerHandle) -> u32;
    fn serica_player_chara_profile_label_at(
        player: *const SericaPlayerHandle,
        index: u32,
    ) -> *const c_char;
    fn serica_player_get_chara_profile(
        player: *const SericaPlayerHandle,
        key: *const c_char,
    ) -> f32;

}

fn cstring(name: &str) -> Result<CString, Error> {
    CString::new(name).map_err(|_| Error {
        message: format!("string contains a NUL byte: {name:?}"),
    })
}

/// One Serica player/producer pair.
///
/// Serica requires all calls (including `Drop`) to happen on the thread that
/// created the player; this type is deliberately `!Send + !Sync`.
pub struct Player {
    raw: *mut SericaPlayerHandle,
    _not_send: std::marker::PhantomData<*mut ()>,
}

impl fmt::Debug for Player {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter
            .debug_struct("serica_sys::Player")
            .field("variables", &self.variable_count())
            .finish()
    }
}

impl Player {
    /// Create a CPU-backed producer/player for a loaded model.
    pub fn new(model: &Model) -> Result<Self, Error> {
        let mut error = [0 as c_char; 512];
        let raw = unsafe { serica_player_create(model.handle(), error.as_mut_ptr(), error.len()) };
        if raw.is_null() {
            return Err(last_error(&error));
        }
        Ok(Self {
            raw,
            _not_send: std::marker::PhantomData,
        })
    }

    /// Resize the CPU surface.
    pub fn set_canvas(&mut self, width: u32, height: u32) {
        unsafe { serica_player_set_canvas(self.raw, width, height) };
    }

    /// Build a native frame plan for the current display pose.
    pub fn prepare_plan(&self, width: u32, height: u32) -> Result<crate::Plan, Error> {
        crate::plan::Plan::prepare(self.raw, width, height)
    }

    /// Render the visible surface as straight RGBA8.
    pub fn render_rgba(&mut self, width: u32, height: u32) -> Result<Vec<u8>, Error> {
        let required = unsafe {
            serica_player_render_rgba(
                self.raw,
                width,
                height,
                ptr::null_mut(),
                0,
                ptr::null_mut(),
                0,
            )
        };
        if required == 0 {
            return Err(Error {
                message: "Serica render returned zero bytes".to_owned(),
            });
        }
        let mut pixels = vec![0u8; required];
        let mut error = [0 as c_char; 512];
        let copied = unsafe {
            serica_player_render_rgba(
                self.raw,
                width,
                height,
                pixels.as_mut_ptr(),
                pixels.len(),
                error.as_mut_ptr(),
                error.len(),
            )
        };
        if copied != required {
            return Err(last_error(&error));
        }
        Ok(pixels)
    }

    /// Show the player.
    pub fn show(&mut self) {
        unsafe { serica_player_show(self.raw) };
    }

    /// Hide the player.
    pub fn hide(&mut self) {
        unsafe { serica_player_hide(self.raw) };
    }

    /// Whether the player is hidden.
    pub fn is_hidden(&self) -> bool {
        unsafe { serica_player_is_hidden(self.raw) != 0 }
    }

    /// Start a timeline. Flags: bit 0 multi-play, bit 1 differential, bit 2
    /// skip instant tracks.
    pub fn play_timeline(&mut self, label: &str, flags: u32) -> Result<(), Error> {
        let label = cstring(label)?;
        unsafe { serica_player_play_timeline(self.raw, label.as_ptr(), flags) };
        Ok(())
    }

    /// Stop one timeline, or all when `label` is empty.
    pub fn stop_timeline(&mut self, label: &str) -> Result<(), Error> {
        let label = cstring(label)?;
        unsafe { serica_player_stop_timeline(self.raw, label.as_ptr()) };
        Ok(())
    }

    /// Advance by native 1/60 s ticks.
    pub fn progress(&mut self, frames: f32) {
        unsafe { serica_player_progress(self.raw, frames) };
    }

    /// Whether a timeline is currently active.
    pub fn is_timeline_playing(&self, label: &str) -> bool {
        let Ok(label) = cstring(label) else {
            return false;
        };
        unsafe { serica_player_is_timeline_playing(self.raw, label.as_ptr()) != 0 }
    }

    /// Whether a timeline has an authored loop range.
    pub fn is_loop_timeline(&self, label: &str) -> bool {
        let Ok(label) = cstring(label) else {
            return false;
        };
        unsafe { serica_player_is_loop_timeline(self.raw, label.as_ptr()) != 0 }
    }

    /// Total frame count; zero for looping timelines in Serica.
    pub fn timeline_total_frame_count(&self, label: &str) -> f32 {
        let Ok(label) = cstring(label) else {
            return 0.0;
        };
        unsafe { serica_player_timeline_total_frame_count(self.raw, label.as_ptr()) }
    }

    /// Number of model variables.
    pub fn variable_count(&self) -> u32 {
        unsafe { serica_player_count_variables(self.raw) }
    }

    /// Variable label by index.
    pub fn variable_label_at(&self, index: u32) -> Option<String> {
        if index >= self.variable_count() {
            return None;
        }
        let pointer = unsafe { serica_player_variable_label_at(self.raw, index) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Current variable value.
    pub fn get_variable(&self, name: &str) -> f32 {
        let Ok(name) = cstring(name) else {
            return 0.0;
        };
        unsafe { serica_player_get_variable(self.raw, name.as_ptr()) }
    }

    /// Set a variable immediately (`duration` and `easing` are native ticks).
    pub fn set_variable(
        &mut self,
        name: &str,
        value: f32,
        duration: f32,
        easing: f32,
    ) -> Result<(), Error> {
        let name = cstring(name)?;
        unsafe { serica_player_set_variable(self.raw, name.as_ptr(), value, duration, easing) };
        Ok(())
    }

    /// Number of main timelines.
    pub fn main_timeline_count(&self) -> u32 {
        unsafe { serica_player_count_main_timelines(self.raw) }
    }

    /// Main timeline label by index.
    pub fn main_timeline_label_at(&self, index: u32) -> Option<String> {
        if index >= self.main_timeline_count() {
            return None;
        }
        let pointer = unsafe { serica_player_main_timeline_label_at(self.raw, index) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Number of differential timelines.
    pub fn diff_timeline_count(&self) -> u32 {
        unsafe { serica_player_count_diff_timelines(self.raw) }
    }

    /// Differential timeline label by index.
    pub fn diff_timeline_label_at(&self, index: u32) -> Option<String> {
        if index >= self.diff_timeline_count() {
            return None;
        }
        let pointer = unsafe { serica_player_diff_timeline_label_at(self.raw, index) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Player translation.
    pub fn set_coord(&mut self, x: f32, y: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_coord(self.raw, x, y, duration, easing) };
    }

    /// Player translation getter.
    pub fn coord(&self) -> (f32, f32) {
        let mut x = 0.0;
        let mut y = 0.0;
        unsafe { serica_player_get_coord(self.raw, &mut x, &mut y) };
        (x, y)
    }

    /// Player scale.
    pub fn set_scale(&mut self, scale: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_scale(self.raw, scale, duration, easing) };
    }

    /// Player scale getter.
    pub fn scale(&self) -> f32 {
        unsafe { serica_player_get_scale(self.raw) }
    }

    /// Player rotation in radians.
    pub fn set_rot(&mut self, radians: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_rot(self.raw, radians, duration, easing) };
    }

    /// Player rotation getter.
    pub fn rot(&self) -> f32 {
        unsafe { serica_player_get_rot(self.raw) }
    }

    /// Player color as `0xRRGGBBAA`.
    pub fn set_color(&mut self, rgba: u32, duration: f32, easing: f32) {
        unsafe { serica_player_set_color(self.raw, rgba, duration, easing) };
    }

    /// Player color getter.
    pub fn color(&self) -> u32 {
        unsafe { serica_player_get_color(self.raw) }
    }

    /// Grayscale amount.
    pub fn set_grayscale(&mut self, value: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_grayscale(self.raw, value, duration, easing) };
    }

    /// Grayscale getter.
    pub fn grayscale(&self) -> f32 {
        unsafe { serica_player_get_grayscale(self.raw) }
    }

    /// Mesh tessellation ratio.
    pub fn set_mesh_division_ratio(&mut self, value: f32) {
        unsafe { serica_player_set_mesh_division_ratio(self.raw, value) };
    }

    /// Mesh tessellation ratio getter.
    pub fn mesh_division_ratio(&self) -> f32 {
        unsafe { serica_player_get_mesh_division_ratio(self.raw) }
    }

    /// Hair scale.
    pub fn set_hair_scale(&mut self, value: f32) {
        unsafe { serica_player_set_hair_scale(self.raw, value) };
    }

    /// Hair scale getter.
    pub fn hair_scale(&self) -> f32 {
        unsafe { serica_player_get_hair_scale(self.raw) }
    }

    /// Bust scale.
    pub fn set_bust_scale(&mut self, value: f32) {
        unsafe { serica_player_set_bust_scale(self.raw, value) };
    }

    /// Bust scale getter.
    pub fn bust_scale(&self) -> f32 {
        unsafe { serica_player_get_bust_scale(self.raw) }
    }

    /// Parts scale.
    pub fn set_parts_scale(&mut self, value: f32) {
        unsafe { serica_player_set_parts_scale(self.raw, value) };
    }

    /// Parts scale getter.
    pub fn parts_scale(&self) -> f32 {
        unsafe { serica_player_get_parts_scale(self.raw) }
    }

    /// Smoothing flag.
    pub fn set_smoothing(&mut self, enabled: bool) {
        unsafe { serica_player_set_smoothing(self.raw, i32::from(enabled)) };
    }

    /// Smoothing getter.
    pub fn smoothing(&self) -> bool {
        unsafe { serica_player_get_smoothing(self.raw) != 0 }
    }

    /// Queuing flag.
    pub fn set_queuing(&mut self, enabled: bool) {
        unsafe { serica_player_set_queuing(self.raw, i32::from(enabled)) };
    }

    /// Queuing getter.
    pub fn queuing(&self) -> bool {
        unsafe { serica_player_get_queuing(self.raw) != 0 }
    }

    /// Blink control.
    pub fn set_blink_enabled(&mut self, enabled: bool) {
        unsafe { serica_player_set_blink_enabled(self.raw, i32::from(enabled)) };
    }

    /// Blink control getter.
    pub fn blink_enabled(&self) -> bool {
        unsafe { serica_player_get_blink_enabled(self.raw) != 0 }
    }

    /// Outer force for a physics group.
    pub fn set_outer_force(
        &mut self,
        name: &str,
        x: f32,
        y: f32,
        duration: f32,
        easing: f32,
    ) -> Result<(), Error> {
        let name = cstring(name)?;
        unsafe { serica_player_set_outer_force(self.raw, name.as_ptr(), x, y, duration, easing) };
        Ok(())
    }

    /// Outer force getter.
    pub fn outer_force(&self, name: &str) -> (f32, f32) {
        let Ok(name) = cstring(name) else {
            return (0.0, 0.0);
        };
        let mut x = 0.0;
        let mut y = 0.0;
        unsafe { serica_player_get_outer_force(self.raw, name.as_ptr(), &mut x, &mut y) };
        (x, y)
    }

    /// Start wind.
    pub fn start_wind(&mut self, start: f32, goal: f32, speed: f32, low: f32, high: f32) {
        unsafe { serica_player_start_wind(self.raw, start, goal, speed, low, high) };
    }

    /// Stop wind.
    pub fn stop_wind(&mut self) {
        unsafe { serica_player_stop_wind(self.raw) };
    }

    /// Suitable clear color as `0xRRGGBBAA`.
    pub fn suitable_clear_color(&self) -> u32 {
        unsafe { serica_player_get_suitable_clear_color(self.raw) }
    }

    /// Character height.
    pub fn chara_height(&self) -> f32 {
        unsafe { serica_player_get_chara_height(self.raw) }
    }

    /// Opaque Serica player state (`SERICAP1`).
    pub fn capture_state(&self) -> Vec<u8> {
        let required = unsafe { serica_player_capture_state(self.raw, ptr::null_mut(), 0) };
        if required == 0 {
            return Vec::new();
        }
        let mut bytes = vec![0u8; required + 1];
        let copied = unsafe {
            serica_player_capture_state(self.raw, bytes.as_mut_ptr() as *mut c_char, bytes.len())
        };
        bytes.truncate(copied.min(required));
        bytes
    }
}

impl Player {
    /// Restore a `SERICAP1` state blob captured by [`Self::capture_state`].
    pub fn restore_state(&mut self, data: &[u8]) -> Result<(), Error> {
        let ok = unsafe {
            serica_player_restore_state(self.raw, data.as_ptr() as *const c_char, data.len())
        };
        if ok == 0 {
            return Err(Error {
                message: "Serica rejected the saved state".to_owned(),
            });
        }
        Ok(())
    }

    /// Whether any timeline is animating.
    pub fn is_animating(&self) -> bool {
        unsafe { serica_player_is_animating(self.raw) != 0 }
    }

    /// Whether the last frame changed.
    pub fn is_modified(&self) -> bool {
        unsafe { serica_player_is_modified(self.raw) != 0 }
    }

    /// Recreate the model core.
    pub fn init_core(&mut self) {
        unsafe { serica_player_init_core(self.raw) };
    }

    /// Finish all non-looping timelines immediately.
    pub fn skip(&mut self) {
        unsafe { serica_player_skip(self.raw) };
    }

    /// Advance one frame through the remaining non-looping timelines.
    pub fn pass(&mut self) {
        unsafe { serica_player_pass(self.raw) };
    }

    /// Step one frame.
    pub fn step(&mut self) {
        unsafe { serica_player_step(self.raw) };
    }

    /// Set a differential variable.
    pub fn set_variable_diff(
        &mut self,
        module: &str,
        name: &str,
        value: f32,
        duration: f32,
        easing: f32,
    ) -> Result<(), Error> {
        let module = cstring(module)?;
        let name = cstring(name)?;
        unsafe {
            serica_player_set_variable_diff(
                self.raw,
                module.as_ptr(),
                name.as_ptr(),
                value,
                duration,
                easing,
            )
        };
        Ok(())
    }

    /// Differential variable getter.
    pub fn get_variable_diff(&self, module: &str, name: &str) -> f32 {
        let Ok(module) = cstring(module) else {
            return 0.0;
        };
        let Ok(name) = cstring(name) else {
            return 0.0;
        };
        unsafe { serica_player_get_variable_diff(self.raw, module.as_ptr(), name.as_ptr()) }
    }

    /// Number of keyframes for a variable.
    pub fn variable_frame_count(&self, index: u32) -> u32 {
        unsafe { serica_player_count_variable_frames(self.raw, index) }
    }

    /// Variable keyframe label.
    pub fn variable_frame_label_at(&self, index: u32, frame: u32) -> Option<String> {
        if frame >= self.variable_frame_count(index) {
            return None;
        }
        let pointer = unsafe { serica_player_variable_frame_label_at(self.raw, index, frame) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Variable keyframe value.
    pub fn variable_frame_value_at(&self, index: u32, frame: u32) -> f32 {
        unsafe { serica_player_variable_frame_value_at(self.raw, index, frame) }
    }

    /// Number of active timelines.
    pub fn playing_timeline_count(&self) -> u32 {
        unsafe { serica_player_count_playing_timelines(self.raw) }
    }

    /// Active timeline label.
    pub fn playing_timeline_label_at(&self, index: u32) -> Option<String> {
        if index >= self.playing_timeline_count() {
            return None;
        }
        let pointer = unsafe { serica_player_playing_timeline_label_at(self.raw, index) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Active timeline flags.
    pub fn playing_timeline_flags_at(&self, index: u32) -> u32 {
        unsafe { serica_player_playing_timeline_flags_at(self.raw, index) }
    }

    /// Blend ratio of an active timeline.
    pub fn set_timeline_blend_ratio(
        &mut self,
        label: &str,
        ratio: f32,
        duration: f32,
        easing: f32,
        stop: bool,
    ) -> Result<(), Error> {
        let label = cstring(label)?;
        unsafe {
            serica_player_set_timeline_blend_ratio(
                self.raw,
                label.as_ptr(),
                ratio,
                duration,
                easing,
                i32::from(stop),
            )
        };
        Ok(())
    }

    /// Blend ratio getter.
    pub fn timeline_blend_ratio(&self, label: &str) -> f32 {
        let Ok(label) = cstring(label) else {
            return 0.0;
        };
        unsafe { serica_player_get_timeline_blend_ratio(self.raw, label.as_ptr()) }
    }

    /// Fade a timeline in.
    pub fn fade_in_timeline(&mut self, label: &str, frames: f32, easing: f32) -> Result<(), Error> {
        let label = cstring(label)?;
        unsafe { serica_player_fade_in_timeline(self.raw, label.as_ptr(), frames, easing) };
        Ok(())
    }

    /// Fade a timeline out.
    pub fn fade_out_timeline(
        &mut self,
        label: &str,
        frames: f32,
        easing: f32,
    ) -> Result<(), Error> {
        let label = cstring(label)?;
        unsafe { serica_player_fade_out_timeline(self.raw, label.as_ptr(), frames, easing) };
        Ok(())
    }

    /// Timed color.
    pub fn set_color_timed(&mut self, rgba: u32, duration: f32, easing: f32) {
        unsafe { serica_player_set_color_timed(self.raw, rgba, duration, easing) };
    }

    /// Timed grayscale.
    pub fn set_grayscale_timed(&mut self, value: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_grayscale_timed(self.raw, value, duration, easing) };
    }

    /// Outer rotation.
    pub fn set_outer_rot(&mut self, radians: f32, duration: f32, easing: f32) {
        unsafe { serica_player_set_outer_rot(self.raw, radians, duration, easing) };
    }

    /// Outer rotation getter.
    pub fn outer_rot(&self) -> f32 {
        unsafe { serica_player_get_outer_rot(self.raw) }
    }

    /// Original-scale flag.
    pub fn set_as_original_scale(&mut self, enabled: bool) {
        unsafe { serica_player_set_as_original_scale(self.raw, i32::from(enabled)) };
    }

    /// Original-scale flag getter.
    pub fn is_as_original_scale(&self) -> bool {
        unsafe { serica_player_is_as_original_scale(self.raw) != 0 }
    }

    /// Official `GetState` subset.
    pub fn get_state(&self, name: &str) -> f32 {
        let Ok(name) = cstring(name) else {
            return 0.0;
        };
        unsafe { serica_player_get_state(self.raw, name.as_ptr()) }
    }

    /// Stereovision enabled.
    pub fn set_stereovision_enabled(&mut self, enabled: bool) {
        unsafe { serica_player_set_stereovision_enabled(self.raw, i32::from(enabled)) };
    }

    /// Stereovision enabled getter.
    pub fn stereovision_enabled(&self) -> bool {
        unsafe { serica_player_get_stereovision_enabled(self.raw) != 0 }
    }

    /// Stereovision volume.
    pub fn set_stereovision_volume(&mut self, value: f32) {
        unsafe { serica_player_set_stereovision_volume(self.raw, value) };
    }

    /// Stereovision volume getter.
    pub fn stereovision_volume(&self) -> f32 {
        unsafe { serica_player_get_stereovision_volume(self.raw) }
    }

    /// Stereovision parallax ratio.
    pub fn set_stereovision_parallax(&mut self, value: f32) {
        unsafe { serica_player_set_stereovision_parallax(self.raw, value) };
    }

    /// Stereovision parallax getter.
    pub fn stereovision_parallax(&self) -> f32 {
        unsafe { serica_player_get_stereovision_parallax(self.raw) }
    }

    /// Stereovision render screen.
    pub fn set_stereovision_screen(&mut self, screen: u32) {
        unsafe { serica_player_set_stereovision_screen(self.raw, screen) };
    }

    /// Stereovision render screen getter.
    pub fn stereovision_screen(&self) -> u32 {
        unsafe { serica_player_get_stereovision_screen(self.raw) }
    }

    /// Character profile availability.
    pub fn chara_profile_available(&self) -> bool {
        unsafe { serica_player_chara_profile_available(self.raw) != 0 }
    }

    /// Number of character profiles.
    pub fn chara_profile_count(&self) -> u32 {
        unsafe { serica_player_count_chara_profiles(self.raw) }
    }

    /// Character profile label.
    pub fn chara_profile_label_at(&self, index: u32) -> Option<String> {
        if index >= self.chara_profile_count() {
            return None;
        }
        let pointer = unsafe { serica_player_chara_profile_label_at(self.raw, index) };
        if pointer.is_null() {
            return None;
        }
        Some(copy_string(pointer))
    }

    /// Character profile value.
    pub fn chara_profile(&self, key: &str) -> f32 {
        let Ok(key) = cstring(key) else {
            return 0.0;
        };
        unsafe { serica_player_get_chara_profile(self.raw, key.as_ptr()) }
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { serica_player_free(self.raw) };
            self.raw = ptr::null_mut();
        }
    }
}
