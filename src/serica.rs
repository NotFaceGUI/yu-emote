//! Serica-backed model and player wrapper.
//!
//! This module is the safe Rust facade over `serica_sys`: model loading,
//! timeline/variable state and CPU compositing all go through the vendored
//! Serica C++ core. [`SericaEmote`] is re-exported as
//! [`crate::runtime::Emote`]; the kernel-facing facade is
//! [`crate::player::EmotePlayer`].

use std::collections::BTreeMap;
use std::fs;
use std::path::Path;

use crate::error::EmoteError;
use crate::texture::DecodedTexture;

/// One CPU-composited frame in straight, top-left RGBA8.
#[derive(Clone, Debug, PartialEq)]
pub struct CpuFrame {
    /// Frame width in pixels.
    pub width: u32,
    /// Frame height in pixels.
    pub height: u32,
    /// Dense RGBA8 rows, `width * height * 4` bytes.
    pub pixels: Vec<u8>,
}

impl CpuFrame {
    /// Number of pixels.
    pub fn pixel_count(&self) -> usize {
        self.width as usize * self.height as usize
    }

    /// Number of pixels with a non-zero alpha channel.
    pub fn visible_pixels(&self) -> usize {
        self.pixels
            .chunks_exact(4)
            .filter(|pixel| pixel[3] != 0)
            .count()
    }
}

/// A loaded Serica model and its CPU player.
///
/// Serica players are thread-affine; this type is intentionally not `Send`.
pub struct SericaEmote {
    model: serica_sys::Model,
    player: serica_sys::Player,
    key: Option<u32>,
    playing: Option<Playing>,
    canvas: [u32; 2],
}

impl std::fmt::Debug for SericaEmote {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter
            .debug_struct("SericaEmote")
            .field("key", &self.key)
            .field("timelines", &self.model.timeline_count())
            .field("variables", &self.player.variable_count())
            .finish()
    }
}

#[derive(Clone, Debug)]
struct Playing {
    label: String,
    looping: bool,
}

impl SericaEmote {
    /// Load a PSB/MDF byte slice with an optional per-game key.
    pub fn from_bytes(bytes: &[u8], key: Option<u32>) -> Result<Self, EmoteError> {
        let model = serica_sys::Model::load(bytes, key, true)?;
        let mut player = serica_sys::Player::new(&model)?;
        player.show();
        let screen = model.screen();
        let canvas = [
            if screen.width == 0 { 800 } else { screen.width },
            if screen.height == 0 {
                1080
            } else {
                screen.height
            },
        ];
        Ok(Self {
            model,
            player,
            key,
            playing: None,
            canvas,
        })
    }

    /// Load a PSB/MDF file with an optional per-game key.
    pub fn load(path: impl AsRef<Path>, key: Option<u32>) -> Result<Self, EmoteError> {
        Self::from_bytes(&fs::read(path)?, key)
    }

    /// Per-game key supplied at load time.
    pub fn key(&self) -> Option<u32> {
        self.key
    }

    /// Authored screen size (`screenSize`), falling back to `800x1080`.
    pub fn screen_size(&self) -> [f32; 2] {
        let screen = self.model.screen();
        let width = if screen.width == 0 { 800 } else { screen.width };
        let height = if screen.height == 0 {
            1080
        } else {
            screen.height
        };
        [width as f32, height as f32]
    }

    /// Authored screen origin.
    pub fn origin(&self) -> [f32; 2] {
        let screen = self.model.screen();
        [screen.origin_x as f32, screen.origin_y as f32]
    }

    /// Base motion label.
    pub fn base_motion(&self) -> String {
        self.model.base_motion()
    }

    /// Base character label.
    pub fn base_chara(&self) -> String {
        self.model.base_chara()
    }

    /// All timeline labels in authored order.
    pub fn timeline_names(&self) -> Vec<String> {
        (0..self.model.timeline_count())
            .filter_map(|index| self.model.timeline(index).map(|timeline| timeline.label))
            .collect()
    }

    /// Timeline metadata in authored order.
    pub fn timelines(&self) -> Vec<serica_sys::Timeline> {
        (0..self.model.timeline_count())
            .filter_map(|index| self.model.timeline(index))
            .collect()
    }

    /// Current variable values, sorted by label.
    pub fn variables(&self) -> BTreeMap<String, f32> {
        let mut values = BTreeMap::new();
        for index in 0..self.player.variable_count() {
            if let Some(label) = self.player.variable_label_at(index) {
                values.insert(label.clone(), self.player.get_variable(&label));
            }
        }
        values
    }

    /// Apply a batch of immediate variable writes and refresh the pose.
    pub fn set_variables(&mut self, values: &BTreeMap<String, f64>) -> Result<(), EmoteError> {
        for (name, value) in values {
            self.player.set_variable(name, *value as f32, 0.0, 0.0)?;
        }
        if !values.is_empty() {
            self.player.progress(0.0);
        }
        Ok(())
    }

    /// Start a timeline. `looping` restarts a non-looping clip when it ends.
    pub fn play_timeline(&mut self, label: &str, looping: bool) -> Result<(), EmoteError> {
        self.play_timeline_flags(label, 0, looping)
    }

    /// Start a timeline with explicit Serica playback flags.
    pub fn play_timeline_flags(
        &mut self,
        label: &str,
        flags: u32,
        looping: bool,
    ) -> Result<(), EmoteError> {
        if !self.timeline_names().iter().any(|name| name == label) {
            return Err(EmoteError::UnknownTimeline(label.to_owned()));
        }
        self.player.play_timeline(label, flags)?;
        self.playing = Some(Playing {
            label: label.to_owned(),
            looping,
        });
        Ok(())
    }

    /// Stop one timeline, or all when `label` is empty.
    pub fn stop_timeline(&mut self, label: &str) -> Result<(), EmoteError> {
        self.player.stop_timeline(label)?;
        if label.is_empty()
            || self
                .playing
                .as_ref()
                .is_some_and(|play| play.label == label)
        {
            self.playing = None;
        }
        Ok(())
    }

    /// Advance by native 1/60 s ticks.
    pub fn advance_ticks(&mut self, ticks: f32) -> Result<(), EmoteError> {
        self.player.progress(ticks.max(0.0));
        if let Some(playing) = self.playing.clone() {
            if !self.player.is_timeline_playing(&playing.label) {
                if playing.looping {
                    self.player.play_timeline(&playing.label, 0)?;
                } else {
                    self.playing = None;
                }
            }
        }
        Ok(())
    }

    /// Advance by seconds at the native 60 Hz tick rate.
    pub fn advance_seconds(&mut self, seconds: f32) -> Result<(), EmoteError> {
        self.advance_ticks(seconds * crate::EMOTE_TICKS_PER_SECOND)
    }

    /// Whether the named timeline is currently active.
    pub fn is_timeline_playing(&self, label: &str) -> bool {
        self.player.is_timeline_playing(label)
    }

    /// Whether Serica reports an authored loop range for the timeline.
    pub fn is_loop_timeline(&self, label: &str) -> bool {
        self.player.is_loop_timeline(label)
    }

    /// Current player canvas.
    pub fn canvas(&self) -> [u32; 2] {
        self.canvas
    }

    /// Set the player canvas used by [`Self::render_cpu`].
    pub fn set_canvas(&mut self, canvas: [u32; 2]) {
        self.canvas = [canvas[0].max(1), canvas[1].max(1)];
        self.player.set_canvas(self.canvas[0], self.canvas[1]);
    }

    /// Show the character.
    pub fn show(&mut self) {
        self.player.show();
    }

    /// Hide the character.
    pub fn hide(&mut self) {
        self.player.hide();
    }

    /// Whether the character is hidden.
    pub fn is_hidden(&self) -> bool {
        self.player.is_hidden()
    }

    /// Access the underlying Serica player for official-shaped calls.
    pub fn player(&self) -> &serica_sys::Player {
        &self.player
    }

    /// Mutable access to the underlying Serica player.
    pub fn player_mut(&mut self) -> &mut serica_sys::Player {
        &mut self.player
    }

    /// Render the current pose with Serica's CPU compositor.
    pub fn render_cpu(&mut self, canvas: [u32; 2]) -> Result<CpuFrame, EmoteError> {
        let width = canvas[0].max(1);
        let height = canvas[1].max(1);
        let pixels = self.player.render_rgba(width, height)?;
        Ok(CpuFrame {
            width,
            height,
            pixels,
        })
    }

    /// Render the current pose at the authored screen size.
    pub fn render_cpu_native(&mut self) -> Result<CpuFrame, EmoteError> {
        let width = self.canvas[0];
        let height = self.canvas[1];
        self.render_cpu([width, height])
    }

    /// Decoded texture pages keyed by atlas index.
    pub fn textures(&self) -> Result<BTreeMap<u32, DecodedTexture>, EmoteError> {
        let mut pages = BTreeMap::new();
        for index in 0..self.model.atlas_count() {
            let Some((width, height)) = self.model.atlas_size(index) else {
                continue;
            };
            let Some(rgba8) = self.model.atlas_rgba(index) else {
                continue;
            };
            pages.insert(
                index,
                DecodedTexture {
                    width,
                    height,
                    rgba8,
                },
            );
        }
        Ok(pages)
    }

    /// Atlas labels in index order.
    pub fn atlas_names(&self) -> Vec<String> {
        (0..self.model.atlas_count())
            .filter_map(|index| self.model.atlas_name(index))
            .collect()
    }
}
