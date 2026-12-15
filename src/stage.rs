//! Multi-player stage for engine integration.
//!
//! A YU-RIS scene can show several E-mote characters at once, each addressed by
//! its standing-picture layer identifier. [`EmoteStage`] owns the players, maps
//! parsed `EMOTE` requests to the addressed player, advances them together and
//! renders each one into a caller-provided texture.

use std::collections::BTreeMap;

use crate::error::EmoteError;
use crate::gpu::GpuStats;
use crate::player::{EmoteDevice, EmotePlayer, EmotePlayerOptions};
use crate::runtime::TimelinePlayMode;
use crate::serica::SericaEmote;
use crate::yuris::{EmoteAction, EmoteConfig, EmoteInfoRequest, EmoteRequest};

/// One loaded character.
struct StageEntry {
    player: EmotePlayer,
    width: u32,
    height: u32,
}

/// Result of applying one `EMOTE` request.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EmoteStageReport {
    /// Addressed identifier, or `None` for a global tuning request.
    pub id: Option<String>,
    /// Number of actions applied.
    pub actions: usize,
    /// Argument names that were not consumed.
    pub ignored: Vec<String>,
}

/// Answers to one `EMOTEINFO` request.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EmoteInfoAnswer {
    /// Whether any timeline is active; `None` when not requested.
    pub animation: Option<bool>,
    /// Whether the requested timeline is active; `None` when not requested.
    pub label: Option<bool>,
}

/// Multiple E-mote players keyed by layer or character identifier.
pub struct EmoteStage {
    device: EmoteDevice,
    players: BTreeMap<String, StageEntry>,
    config: EmoteConfig,
    key: Option<u32>,
    suspended: bool,
}

impl EmoteStage {
    /// Create an empty stage over a host device.
    pub fn new(device: EmoteDevice) -> Self {
        Self {
            device,
            players: BTreeMap::new(),
            config: EmoteConfig::default(),
            key: None,
            suspended: false,
        }
    }

    /// Default body key used by subsequent loads.
    pub fn set_key(&mut self, key: Option<u32>) {
        self.key = key;
    }

    /// Current default body key.
    pub const fn key(&self) -> Option<u32> {
        self.key
    }

    /// Host device.
    pub const fn device(&self) -> &EmoteDevice {
        &self.device
    }

    /// Load or replace one player from PSB bytes.
    ///
    /// The player canvas is the model's authored screen size, so the resulting
    /// texture can be placed as a layer without an extra fit transform.
    pub fn load(&mut self, id: impl Into<String>, bytes: &[u8]) -> Result<[u32; 2], EmoteError> {
        self.load_with_key(id, bytes, self.key)
    }

    /// Load or replace one player with an explicit body key.
    pub fn load_with_key(
        &mut self,
        id: impl Into<String>,
        bytes: &[u8],
        key: Option<u32>,
    ) -> Result<[u32; 2], EmoteError> {
        let emote = SericaEmote::from_bytes(bytes, key)?;
        let size = screen_to_pixels(emote.screen_size());
        let options = EmotePlayerOptions {
            canvas: size,
            ..EmotePlayerOptions::default()
        };
        let mut player = self
            .device
            .create_player_from_emote_with_options(emote, options)?;
        apply_config(&mut player, &self.config)?;
        let id = id.into();
        let previous = self.players.insert(
            id,
            StageEntry {
                player,
                width: size[0],
                height: size[1],
            },
        );
        drop(previous);
        Ok(size)
    }

    /// Load or replace one player from a file.
    pub fn load_file(
        &mut self,
        id: impl Into<String>,
        path: impl AsRef<std::path::Path>,
    ) -> Result<[u32; 2], EmoteError> {
        self.load(id, &std::fs::read(path)?)
    }

    /// Remove one player.
    pub fn remove(&mut self, id: &str) -> bool {
        self.players.remove(id).is_some()
    }

    /// Whether an identifier is loaded.
    pub fn contains(&self, id: &str) -> bool {
        self.players.contains_key(id)
    }

    /// Loaded identifiers in stable order.
    pub fn ids(&self) -> impl Iterator<Item = &str> {
        self.players.keys().map(String::as_str)
    }

    /// Number of loaded players.
    pub fn len(&self) -> usize {
        self.players.len()
    }

    /// Whether the stage has no players.
    pub fn is_empty(&self) -> bool {
        self.players.is_empty()
    }

    /// One player by identifier.
    pub fn player(&self, id: &str) -> Option<&EmotePlayer> {
        self.players.get(id).map(|entry| &entry.player)
    }

    /// One player by identifier, mutably.
    pub fn player_mut(&mut self, id: &str) -> Option<&mut EmotePlayer> {
        self.players.get_mut(id).map(|entry| &mut entry.player)
    }

    /// Authored screen size of one player.
    pub fn screen_size(&self, id: &str) -> Option<[u32; 2]> {
        self.players
            .get(id)
            .map(|entry| [entry.width, entry.height])
    }

    /// Set one player's render canvas (overrides the model's authored
    /// `screenSize` with the engine screen target).
    pub fn set_canvas(&mut self, id: &str, canvas: [u32; 2]) -> bool {
        let canvas = [canvas[0].max(1), canvas[1].max(1)];
        let Some(entry) = self.players.get_mut(id) else {
            return false;
        };
        entry.width = canvas[0];
        entry.height = canvas[1];
        entry.player.set_canvas(canvas[0], canvas[1]);
        true
    }

    /// Apply one parsed request to its addressed player, or to all players for
    /// a global tuning request.
    pub fn apply(&mut self, request: &EmoteRequest) -> Result<EmoteStageReport, EmoteError> {
        let report = EmoteStageReport {
            id: request.id.clone(),
            actions: request.actions.len(),
            ignored: request.ignored.clone(),
        };
        match request.id.as_deref() {
            Some(id) => {
                let entry = self
                    .players
                    .get_mut(id)
                    .ok_or_else(|| EmoteError::UnknownPlayer(id.to_string()))?;
                if !request.config.is_empty() {
                    apply_config(&mut entry.player, &request.config)?;
                }
                for action in &request.actions {
                    apply_action(&mut entry.player, action)?;
                }
            }
            None => {
                if !request.actions.is_empty() {
                    return Err(EmoteError::UnsupportedFeature("EMOTE action without an ID"));
                }
                merge_config(&mut self.config, &request.config);
                for entry in self.players.values_mut() {
                    apply_config(&mut entry.player, &self.config)?;
                }
            }
        }
        Ok(report)
    }

    /// Answer one `EMOTEINFO` request.
    pub fn query_info(&self, request: &EmoteInfoRequest) -> Result<EmoteInfoAnswer, EmoteError> {
        let id = request
            .id
            .as_deref()
            .ok_or(EmoteError::UnsupportedFeature("EMOTEINFO without an ID"))?;
        let entry = self
            .players
            .get(id)
            .ok_or_else(|| EmoteError::UnknownPlayer(id.to_string()))?;
        Ok(EmoteInfoAnswer {
            animation: request.animation.then(|| entry.player.is_animating()),
            label: request
                .label
                .as_deref()
                .map(|label| entry.player.is_timeline_playing(label)),
        })
    }

    /// Freeze all players without discarding their state.
    pub fn suspend(&mut self) {
        self.suspended = true;
    }

    /// Resume all players.
    pub fn resume(&mut self) {
        self.suspended = false;
    }

    /// Whether the stage is suspended.
    pub const fn is_suspended(&self) -> bool {
        self.suspended
    }

    /// Advance every player by the same elapsed time.
    pub fn advance(&mut self, milliseconds: f32) -> Result<(), EmoteError> {
        if self.suspended {
            return Ok(());
        }
        for entry in self.players.values_mut() {
            entry.player.update_milliseconds(milliseconds)?;
        }
        Ok(())
    }

    /// Render one player with the deterministic CPU compositor.
    pub fn render_cpu(&mut self, id: &str) -> Result<crate::soft::RenderImage, EmoteError> {
        let entry = self
            .players
            .get_mut(id)
            .ok_or_else(|| EmoteError::UnknownPlayer(id.to_string()))?;
        let (image, _stats) = entry.player.render_cpu()?;
        Ok(image)
    }

    /// Render one player into a texture with a transparent clear on the native
    /// path.
    pub fn render(&mut self, id: &str, target: &wgpu::Texture) -> Result<GpuStats, EmoteError> {
        self.render_with_clear(id, target, Some([0, 0, 0, 0]))
    }

    /// Render one player into a texture with an explicit clear color.
    pub fn render_with_clear(
        &mut self,
        id: &str,
        target: &wgpu::Texture,
        clear: Option<[u8; 4]>,
    ) -> Result<GpuStats, EmoteError> {
        let entry = self
            .players
            .get_mut(id)
            .ok_or_else(|| EmoteError::UnknownPlayer(id.to_string()))?;
        entry.player.render_to(target, clear)
    }
}

fn apply_action(player: &mut EmotePlayer, action: &EmoteAction) -> Result<(), EmoteError> {
    match action {
        EmoteAction::Skip => player.skip(),
        EmoteAction::Variable {
            name,
            value,
            fade_ms,
        } => {
            let duration = fade_frames(*fade_ms);
            player.set_variable_timed(name, *value, duration, 0.0)
        }
        EmoteAction::Play {
            label,
            difference,
            fade_ms,
            ratio,
        } => {
            let flags = if *difference { (1 << 0) | (1 << 1) } else { 0 };
            player.play_timeline_mode(
                label,
                TimelinePlayMode {
                    flags,
                    looping: false,
                },
            )?;
            if let Some(ratio) = ratio {
                let duration = fade_frames(*fade_ms);
                player.set_timeline_blend_ratio(label, *ratio, duration, 0.0, false)?;
            }
            Ok(())
        }
        EmoteAction::Stop { label, fade_ms } => {
            let duration = fade_frames(*fade_ms);
            if duration <= 0.0 {
                player.stop_timeline(label)
            } else {
                player.set_timeline_blend_ratio(label, 0.0, duration, 0.0, true)
            }
        }
    }
}

fn apply_config(player: &mut EmotePlayer, config: &EmoteConfig) -> Result<(), EmoteError> {
    if let Some(value) = config.hair {
        player.set_hair_scale(value / 256.0)?;
    }
    if let Some(value) = config.bust {
        player.set_bust_scale(value / 256.0)?;
    }
    if let Some(value) = config.parts {
        player.set_parts_scale(value / 256.0)?;
    }
    if let Some(value) = config.smooth {
        player.set_smoothing(value != 0.0);
    }
    Ok(())
}

fn merge_config(target: &mut EmoteConfig, source: &EmoteConfig) {
    if source.hair.is_some() {
        target.hair = source.hair;
    }
    if source.bust.is_some() {
        target.bust = source.bust;
    }
    if source.parts.is_some() {
        target.parts = source.parts;
    }
    if source.smooth.is_some() {
        target.smooth = source.smooth;
    }
}

fn fade_frames(milliseconds: f32) -> f32 {
    if milliseconds.is_finite() {
        (milliseconds.max(0.0) * 0.06).max(0.0)
    } else {
        0.0
    }
}

fn screen_to_pixels(size: [f32; 2]) -> [u32; 2] {
    [
        size[0].max(1.0).ceil().min(u32::MAX as f32) as u32,
        size[1].max(1.0).ceil().min(u32::MAX as f32) as u32,
    ]
}
