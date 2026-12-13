//! Model + playback facade over the vendored Serica runtime.
//!
//! The old `eluna`-backed loader is gone. [`Emote`] is the Serica-backed
//! runtime; the raw container tooling (`psb-dump`/`psb-key-search`) is not
//! restored yet and no longer gates the runtime.

pub use crate::serica::{CpuFrame, SericaEmote as Emote};

/// Native runtime tick rate (1/60 s), matching the official player.
pub const EMOTE_TICKS_PER_SECOND: f32 = 60.0;

/// Timeline playback flags and looping preference.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TimelinePlayMode {
    /// Serica/official playback flags (bit 0 multi-play, bit 1 differential,
    /// bit 2 skip instant tracks).
    pub flags: u32,
    /// Restart a non-looping clip when it ends.
    pub looping: bool,
}

impl TimelinePlayMode {
    /// Play once and replace existing timelines.
    pub const ONCE: Self = Self {
        flags: 0,
        looping: false,
    };
    /// Play once and restart when it reaches the end.
    pub const LOOP: Self = Self {
        flags: 0,
        looping: true,
    };
    /// Multi-play, non-differential.
    pub const PARALLEL: Self = Self {
        flags: 1 << 0,
        looping: false,
    };
    /// Differential playback.
    pub const DIFFERENCE: Self = Self {
        flags: 1 << 1,
        looping: false,
    };
    /// Multi-play differential.
    pub const PARALLEL_DIFFERENCE: Self = Self {
        flags: (1 << 0) | (1 << 1),
        looping: false,
    };

    /// Build a mode from raw `IEmotePlayer::PlayTimeline` flags. The caller
    /// chooses looping separately; the flags themselves only carry the three
    /// official playback bits.
    pub const fn from_flags(flags: u32) -> Self {
        Self {
            flags,
            looping: false,
        }
    }

    /// Set the looping preference.
    pub fn with_looping(mut self, looping: bool) -> Self {
        self.looping = looping;
        self
    }

    /// Whether the mode restarts at the end.
    pub fn is_looping(self) -> bool {
        self.looping
    }

    /// Whether difference playback was requested.
    pub fn is_difference(self) -> bool {
        self.flags & (1 << 1) != 0
    }

    /// Whether multi-play was requested.
    pub fn is_parallel(self) -> bool {
        self.flags & (1 << 0) != 0
    }
}

impl Emote {
    /// Start a timeline with explicit Serica flags and looping preference.
    pub fn play_timeline_mode(
        &mut self,
        label: &str,
        mode: TimelinePlayMode,
    ) -> Result<(), crate::error::EmoteError> {
        self.play_timeline_flags(label, mode.flags, mode.looping)
    }

    /// All motion labels exposed by the model.
    ///
    /// Serica's public model does not currently enumerate the motion tree; the
    /// base motion is the one used for rendering.
    pub fn motion_names(&self) -> Result<Vec<String>, crate::error::EmoteError> {
        Ok(vec![self.base_motion()])
    }

    /// Authored screen size, if present.
    pub fn screen_size_opt(&self) -> Option<[f32; 2]> {
        Some(self.screen_size())
    }
}
