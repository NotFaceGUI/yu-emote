// SPDX-License-Identifier: GPL-3.0-or-later
//! Minimal safe wrapper over the vendored Serica C ABI.
//!
//! This crate owns all `unsafe` FFI. `yu-emote` can keep
//! `#![forbid(unsafe_code)]` and consume these safe handles.

use std::ffi::CStr;
use std::fmt;
use std::os::raw::{c_char, c_int};
use std::ptr;

#[repr(C)]
pub struct SericaModelHandle {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Clone, Copy)]
struct SericaLoadOptions {
    seed: u32,
    has_seed: u8,
    accept_mdf: u8,
    reserved: [u8; 2],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
struct SericaScreen {
    width: u32,
    height: u32,
    origin_x: f64,
    origin_y: f64,
}

extern "C" {
    fn serica_model_load(
        data: *const u8,
        size: usize,
        options: *const SericaLoadOptions,
        error: *mut c_char,
        error_size: usize,
    ) -> *mut SericaModelHandle;
    fn serica_model_free(model: *mut SericaModelHandle);

    fn serica_model_screen(model: *const SericaModelHandle) -> SericaScreen;
    fn serica_model_clear_color(model: *const SericaModelHandle) -> u32;
    fn serica_model_base_motion(model: *const SericaModelHandle) -> *const c_char;
    fn serica_model_base_chara(model: *const SericaModelHandle) -> *const c_char;

    fn serica_model_timeline_count(model: *const SericaModelHandle) -> u32;
    fn serica_model_timeline_label(model: *const SericaModelHandle, index: u32) -> *const c_char;
    fn serica_model_timeline_last_time(model: *const SericaModelHandle, index: u32) -> f64;
    fn serica_model_timeline_diff(model: *const SericaModelHandle, index: u32) -> c_int;
    fn serica_model_timeline_is_loop(model: *const SericaModelHandle, index: u32) -> c_int;
    fn serica_model_timeline_loop_begin(model: *const SericaModelHandle, index: u32) -> f64;
    fn serica_model_timeline_loop_end(model: *const SericaModelHandle, index: u32) -> f64;

    fn serica_model_atlas_count(model: *const SericaModelHandle) -> u32;
    fn serica_model_atlas_name(model: *const SericaModelHandle, index: u32) -> *const c_char;
    fn serica_model_atlas_width(model: *const SericaModelHandle, index: u32) -> u32;
    fn serica_model_atlas_height(model: *const SericaModelHandle, index: u32) -> u32;
    fn serica_model_atlas_copy_rgba(
        model: *const SericaModelHandle,
        index: u32,
        out: *mut u8,
        size: usize,
    ) -> usize;
}

/// Bridge error with the message produced by Serica.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error {
    pub(crate) message: String,
}

impl Error {
    /// Human-readable error text.
    pub fn message(&self) -> &str {
        &self.message
    }
}

impl fmt::Display for Error {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter.write_str(&self.message)
    }
}

impl std::error::Error for Error {}

pub(crate) fn last_error(buffer: &[c_char; 512]) -> Error {
    let message = unsafe { CStr::from_ptr(buffer.as_ptr()) }
        .to_string_lossy()
        .into_owned();
    Error {
        message: if message.is_empty() {
            "Serica model load failed".to_owned()
        } else {
            message
        },
    }
}

pub(crate) fn copy_string(pointer: *const c_char) -> String {
    if pointer.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(pointer) }
        .to_string_lossy()
        .into_owned()
}

/// Screen rectangle authored in the PSB.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Screen {
    /// Width in model pixels.
    pub width: u32,
    /// Height in model pixels.
    pub height: u32,
    /// Horizontal screen origin.
    pub origin_x: f64,
    /// Vertical screen origin.
    pub origin_y: f64,
}

/// One timeline descriptor from the model.
#[derive(Clone, Debug, PartialEq)]
pub struct Timeline {
    /// Authored label.
    pub label: String,
    /// `lastTime` field; `-1` when authored from keyframe extents.
    pub last_time: f64,
    /// Differential timeline marker.
    pub diff: i32,
    /// Authored loop range is present.
    pub is_loop: bool,
    /// Loop start, or `-1`.
    pub loop_begin: f64,
    /// Loop end, or `-1`.
    pub loop_end: f64,
}

/// Decoded Serica model. The handle is immutable after load.
pub struct Model {
    raw: *mut SericaModelHandle,
}

// `PsbModel` is immutable and the C bridge exposes const accessors only.
// Sharing the handle across threads is safe as long as callers do not mutate
// the model concurrently; there is no mutation API.
unsafe impl Send for Model {}
unsafe impl Sync for Model {}

impl fmt::Debug for Model {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter
            .debug_struct("serica_sys::Model")
            .field("timelines", &self.timeline_count())
            .finish()
    }
}

impl Model {
    /// Load a PSB/MDF byte slice.
    ///
    /// `seed` is the per-game E-mote body key. `accept_mdf` enables the MDF
    /// container wrapper.
    pub fn load(bytes: &[u8], seed: Option<u32>, accept_mdf: bool) -> Result<Self, Error> {
        let options = SericaLoadOptions {
            seed: seed.unwrap_or(0),
            has_seed: u8::from(seed.is_some()),
            accept_mdf: u8::from(accept_mdf),
            reserved: [0; 2],
        };
        let mut error = [0 as c_char; 512];
        let raw = unsafe {
            serica_model_load(
                bytes.as_ptr(),
                bytes.len(),
                &options,
                error.as_mut_ptr(),
                error.len(),
            )
        };
        if raw.is_null() {
            return Err(last_error(&error));
        }
        Ok(Self { raw })
    }

    pub(crate) fn handle(&self) -> *const SericaModelHandle {
        self.raw
    }

    /// Authored screen rectangle.
    pub fn screen(&self) -> Screen {
        let screen = unsafe { serica_model_screen(self.raw) };
        Screen {
            width: screen.width,
            height: screen.height,
            origin_x: screen.origin_x,
            origin_y: screen.origin_y,
        }
    }

    /// Clear color as `0xRRGGBBAA` (the PSB/Serica authoring order).
    pub fn clear_color(&self) -> [u8; 4] {
        let packed = unsafe { serica_model_clear_color(self.raw) };
        [
            (packed >> 24) as u8,
            (packed >> 16) as u8,
            (packed >> 8) as u8,
            packed as u8,
        ]
    }

    /// Base motion label.
    pub fn base_motion(&self) -> String {
        copy_string(unsafe { serica_model_base_motion(self.raw) })
    }

    /// Base character label.
    pub fn base_chara(&self) -> String {
        copy_string(unsafe { serica_model_base_chara(self.raw) })
    }

    /// Number of timelines.
    pub fn timeline_count(&self) -> u32 {
        unsafe { serica_model_timeline_count(self.raw) }
    }

    /// Timeline metadata by index.
    pub fn timeline(&self, index: u32) -> Option<Timeline> {
        if index >= self.timeline_count() {
            return None;
        }
        Some(Timeline {
            label: copy_string(unsafe { serica_model_timeline_label(self.raw, index) }),
            last_time: unsafe { serica_model_timeline_last_time(self.raw, index) },
            diff: unsafe { serica_model_timeline_diff(self.raw, index) },
            is_loop: unsafe { serica_model_timeline_is_loop(self.raw, index) } != 0,
            loop_begin: unsafe { serica_model_timeline_loop_begin(self.raw, index) },
            loop_end: unsafe { serica_model_timeline_loop_end(self.raw, index) },
        })
    }

    /// Number of texture pages (atlases).
    pub fn atlas_count(&self) -> u32 {
        unsafe { serica_model_atlas_count(self.raw) }
    }

    /// Atlas label (`tex#0`, ...).
    pub fn atlas_name(&self, index: u32) -> Option<String> {
        if index >= self.atlas_count() {
            return None;
        }
        Some(copy_string(unsafe {
            serica_model_atlas_name(self.raw, index)
        }))
    }

    /// Atlas dimensions.
    pub fn atlas_size(&self, index: u32) -> Option<(u32, u32)> {
        if index >= self.atlas_count() {
            return None;
        }
        Some((
            unsafe { serica_model_atlas_width(self.raw, index) },
            unsafe { serica_model_atlas_height(self.raw, index) },
        ))
    }

    /// Straight RGBA8 atlas pixels, top-left origin.
    pub fn atlas_rgba(&self, index: u32) -> Option<Vec<u8>> {
        if index >= self.atlas_count() {
            return None;
        }
        let required = unsafe { serica_model_atlas_copy_rgba(self.raw, index, ptr::null_mut(), 0) };
        if required == 0 {
            return None;
        }
        let mut pixels = vec![0u8; required];
        let copied = unsafe {
            serica_model_atlas_copy_rgba(self.raw, index, pixels.as_mut_ptr(), pixels.len())
        };
        if copied != required {
            return None;
        }
        Some(pixels)
    }
}

impl Drop for Model {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { serica_model_free(self.raw) };
            self.raw = ptr::null_mut();
        }
    }
}

/// Number of E-mote ticks per second (native runtime rate).
pub const TICKS_PER_SECOND: f32 = 60.0;

/// Parse a per-game key from decimal or `0x`-prefixed text.
pub fn parse_seed(text: &str) -> Option<u32> {
    let text = text.trim();
    if let Some(hex) = text.strip_prefix("0x").or_else(|| text.strip_prefix("0X")) {
        u32::from_str_radix(hex, 16).ok()
    } else {
        text.parse().ok()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_non_psb_bytes() {
        let error = Model::load(b"not a psb", None, false).expect_err("must fail");
        assert!(!error.message().is_empty());
    }

    #[test]
    fn seed_parser_accepts_hex_and_decimal() {
        assert_eq!(parse_seed("0x12345678"), Some(0x1234_5678));
        assert_eq!(parse_seed("1234"), Some(1234));
        assert_eq!(parse_seed("zzz"), None);
    }
}

mod plan;
mod player;
pub use plan::{AtlasInfo, Mesh, Op, OpKind, Plan, SpatialPass};
pub use player::Player;
