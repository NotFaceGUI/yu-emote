//! Kernel-facing player facade over [`crate::serica::SericaEmote`].
//!
//! The GPU path executes Serica's `GpuFramePlan` natively on the host's
//! `wgpu::Device` (normal composite, alpha masks, tint, gain and grayscale).
//! Plans using a blend mode or spatial pass the native renderer does not yet
//! cover fall back to the Serica CPU compositor and its upload path.
//!
//! These types intentionally mirror the official `IEmoteDevice`/`IEmotePlayer`
//! vocabulary used by the YU-RIS kernel.

use std::collections::BTreeMap;

use crate::error::EmoteError;
use crate::gpu::{GpuFrame, GpuStats, TARGET_FORMAT};
use crate::gpu_native::{NativeError, NativeRenderer};
use crate::runtime::{Emote, TimelinePlayMode};
use crate::serica::SericaEmote;
use crate::soft::{RenderImage, SoftStats, ViewTransform};
use crate::texture::DecodedTexture;
use crate::yuris::{Capability, YurisEmote};

/// Version reported by `YSEmote.dll` ordinal 1 in SDK 0.495.
pub const OFFICIAL_INTERFACE_VERSION: u32 = 1000;

/// One native 1/60 s tick.
pub const EMOTE_TICKS_PER_SECOND: f32 = 60.0;

/// Official delta ceiling (milliseconds) used by the YU-RIS engine's
/// per-frame E-mote clock (`FUN_0041aa70`; float constant `10000.0f`).
///
/// A delta strictly greater than this is replaced by a single 60 Hz tick
/// (`EMOTE_UPDATE_RESET_MS`) before being passed to `Progress` as
/// `ms * 0.06` (`FUN_00414b34`). Ordinary frame deltas, including hitches
/// above 100 ms, are *not* clamped: clamping them drops wall-clock time and
/// makes every animation permanently slower than the engine.
pub const EMOTE_UPDATE_MAX_DELTA_MS: f32 = 10000.0;

/// Replacement delta (milliseconds) applied when the real delta exceeds
/// [`EMOTE_UPDATE_MAX_DELTA_MS`] (one 60 Hz frame, `16.6666f`).
pub const EMOTE_UPDATE_RESET_MS: f32 = 16.6666;

/// Convert an engine wall-clock delta (milliseconds) into native 60 Hz
/// E-mote ticks using the official rules.
pub fn official_update_ticks(milliseconds: f32) -> f32 {
    let delta = if !milliseconds.is_finite() || milliseconds <= 0.0 {
        0.0
    } else if milliseconds > EMOTE_UPDATE_MAX_DELTA_MS {
        EMOTE_UPDATE_RESET_MS
    } else {
        milliseconds
    };
    delta * EMOTE_TICKS_PER_SECOND / 1000.0
}

/// Official mask mode.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EmoteMaskMode {
    /// Stencil-reference masks (D3D9 path).
    Stencil,
    /// Alpha coverage masks.
    Alpha,
}

impl EmoteMaskMode {
    /// Default mode.
    pub const DEFAULT: Self = Self::Alpha;
}

/// Device-wide options mirrored from `IEmoteDevice`.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EmoteDeviceOptions {
    /// Screen rectangle used as the default player canvas (`SetScreenRect`).
    pub screen: [u32; 2],
    /// Official mask mode. The Serica path evaluates masks internally; the
    /// facade rejects stencil selection instead of silently substituting.
    pub mask_mode: EmoteMaskMode,
    /// Official `SetMaskRegionClipping`.
    pub mask_region_clipping: bool,
    /// Official `SetProtectTranslucentTextureColor`.
    pub protect_translucent_texture_color: bool,
}

impl Default for EmoteDeviceOptions {
    fn default() -> Self {
        Self {
            screen: [800, 600],
            mask_mode: EmoteMaskMode::DEFAULT,
            mask_region_clipping: true,
            protect_translucent_texture_color: true,
        }
    }
}

/// Shader model reported by the facade.
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
pub enum ShaderModel {
    /// No shader path.
    NoShader,
    /// D3D9 shader model 2 (unavailable).
    Model2,
    /// D3D9 shader model 3 (unavailable).
    Model3,
    /// Host wgpu upload path.
    Wgpu,
}

/// Per-player options.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EmotePlayerOptions {
    /// Render-target size.
    pub canvas: [u32; 2],
    /// Optional outer camera transform.
    pub view: Option<ViewTransform>,
    /// Automatic fit margin; unused when `view` is set.
    pub margin: f32,
}

impl Default for EmotePlayerOptions {
    fn default() -> Self {
        Self {
            canvas: [800, 600],
            view: None,
            margin: 20.0,
        }
    }
}

/// Result of handing one recorded `EMOTE` state to a player.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
pub struct YurisEmoteApplication {
    /// Numeric parameters accepted as PSB variables.
    pub applied_variables: Vec<String>,
    /// Numeric parameters the model does not expose; left untouched.
    pub skipped_variables: Vec<String>,
    /// String parameters matched a timeline and were played (in order).
    pub played_timelines: Vec<String>,
    /// String parameters that matched no timeline; left untouched.
    pub skipped_strings: Vec<String>,
}

/// Official-shaped device facade over Serica and the host device.
pub struct EmoteDevice {
    #[cfg(not(target_arch = "wasm32"))]
    _instance: Option<wgpu::Instance>,
    device: wgpu::Device,
    queue: wgpu::Queue,
    options: EmoteDeviceOptions,
    shader_model: ShaderModel,
    max_texture_size: [u32; 2],
}

impl EmoteDevice {
    /// Create a device over a host-owned `wgpu::Device`/`Queue`.
    pub fn new(
        device: wgpu::Device,
        queue: wgpu::Queue,
        options: EmoteDeviceOptions,
    ) -> Result<Self, EmoteError> {
        if options.mask_mode == EmoteMaskMode::Stencil {
            return Err(EmoteError::UnsupportedFeature(
                "IEmoteDevice::SetMaskMode(stencil)",
            ));
        }
        Ok(Self {
            #[cfg(not(target_arch = "wasm32"))]
            _instance: None,
            device,
            queue,
            options,
            shader_model: ShaderModel::Wgpu,
            max_texture_size: [8192, 8192],
        })
    }

    /// Create a headless device for CLI/tests.
    #[cfg(not(target_arch = "wasm32"))]
    pub fn headless(options: EmoteDeviceOptions) -> Result<(Self, wgpu::AdapterInfo), EmoteError> {
        let (instance, device, queue, info) = crate::gpu::headless_context()?;
        let mut facade = Self::new(device, queue, options)?;
        facade._instance = Some(instance);
        Ok((facade, info))
    }

    /// Device option snapshot.
    pub const fn options(&self) -> EmoteDeviceOptions {
        self.options
    }

    /// Current screen rectangle.
    pub const fn screen_rect(&self) -> [u32; 2] {
        self.options.screen
    }

    /// `IEmoteDevice::SetScreenRect`.
    pub fn set_screen_rect(&mut self, width: u32, height: u32) {
        self.options.screen = [width.max(1), height.max(1)];
    }

    /// `IEmoteDevice::GetMaskMode`.
    pub const fn mask_mode(&self) -> EmoteMaskMode {
        self.options.mask_mode
    }

    /// `IEmoteDevice::SetMaskMode`.
    pub fn set_mask_mode(&mut self, mode: EmoteMaskMode) -> Result<(), EmoteError> {
        if mode == EmoteMaskMode::Stencil {
            return Err(EmoteError::UnsupportedFeature(
                "IEmoteDevice::SetMaskMode(stencil)",
            ));
        }
        self.options.mask_mode = mode;
        Ok(())
    }

    /// `IEmoteDevice::SetMaskRegionClipping`.
    pub fn set_mask_region_clipping(&mut self, state: bool) {
        self.options.mask_region_clipping = state;
    }

    /// `IEmoteDevice::GetMaskRegionClipping`.
    pub const fn mask_region_clipping(&self) -> bool {
        self.options.mask_region_clipping
    }

    /// `IEmoteDevice::SetProtectTranslucentTextureColor`.
    pub fn set_protect_translucent_texture_color(&mut self, state: bool) {
        self.options.protect_translucent_texture_color = state;
    }

    /// `IEmoteDevice::GetProtectTranslucentTextureColor`.
    pub const fn protect_translucent_texture_color(&self) -> bool {
        self.options.protect_translucent_texture_color
    }

    /// `IEmoteDevice::GetAvailableShaderModel`.
    pub const fn available_shader_model(&self) -> ShaderModel {
        ShaderModel::Wgpu
    }

    /// `IEmoteDevice::GetShaderModel`.
    pub const fn shader_model(&self) -> ShaderModel {
        self.shader_model
    }

    /// `IEmoteDevice::SetShaderModel`.
    pub fn set_shader_model(&mut self, model: ShaderModel) -> Result<(), EmoteError> {
        if model == ShaderModel::Wgpu {
            self.shader_model = model;
            Ok(())
        } else {
            Err(EmoteError::UnsupportedFeature(
                "IEmoteDevice::SetShaderModel(D3D9)",
            ))
        }
    }

    /// `IEmoteDevice::SetMipMapEnabled`; mipmaps are not generated.
    pub fn set_mip_map_enabled(&mut self, state: bool) -> Result<(), EmoteError> {
        if state {
            Err(EmoteError::UnsupportedFeature(
                "IEmoteDevice::SetMipMapEnabled",
            ))
        } else {
            Ok(())
        }
    }

    /// `IEmoteDevice::GetMipMapEnabled`.
    pub const fn mip_map_enabled(&self) -> bool {
        false
    }

    /// Maximum texture dimensions.
    pub const fn max_texture_size(&self) -> [u32; 2] {
        self.max_texture_size
    }

    /// `IEmoteDevice::SetMaxTextureSize`.
    pub fn set_max_texture_size(&mut self, width: u32, height: u32) {
        self.max_texture_size = [width.max(1), height.max(1)];
    }

    /// Create a player from PSB bytes, mirroring `IEmoteDevice::CreatePlayer`.
    pub fn create_player(
        &self,
        bytes: &[u8],
        key: Option<u32>,
        motion: Option<&str>,
    ) -> Result<EmotePlayer, EmoteError> {
        EmotePlayer::from_bytes_with_renderer(
            bytes,
            key,
            motion,
            EmotePlayerOptions {
                canvas: self.options.screen,
                ..EmotePlayerOptions::default()
            },
            self.device.clone(),
            self.queue.clone(),
        )
    }

    /// Create a player from an already-loaded runtime.
    pub fn create_player_from_emote(&self, emote: Emote) -> Result<EmotePlayer, EmoteError> {
        self.create_player_from_emote_with_options(
            emote,
            EmotePlayerOptions {
                canvas: self.options.screen,
                ..EmotePlayerOptions::default()
            },
        )
    }

    /// Create a player with explicit options.
    pub fn create_player_from_emote_with_options(
        &self,
        emote: Emote,
        options: EmotePlayerOptions,
    ) -> Result<EmotePlayer, EmoteError> {
        EmotePlayer::with_renderer(self.device.clone(), self.queue.clone(), emote, options)
    }

    /// Host device.
    pub fn device(&self) -> &wgpu::Device {
        &self.device
    }

    /// Host queue.
    pub fn queue(&self) -> &wgpu::Queue {
        &self.queue
    }

    /// Capability reported to YU-RIS.
    pub const fn capability(&self) -> Capability {
        Capability::Ready
    }
}

fn check_motion(emote: &SericaEmote, motion: Option<&str>) -> Result<(), EmoteError> {
    if let Some(name) = motion {
        if name != emote.base_motion() {
            return Err(EmoteError::UnsupportedFeature(
                "only the model's base motion is available",
            ));
        }
    }
    Ok(())
}

/// Support classification for an official SDK method.
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
pub enum OfficialSupport {
    /// Implemented and exercised by the Serica backend.
    Supported,
    /// State/validation only, without a distinct renderer effect.
    StateOnly,
    /// Explicitly rejected.
    Unsupported,
    /// Not meaningful for this host shape.
    NotApplicable,
}

/// Public support ledger for the official-shaped facade.
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
pub struct OfficialApiSupport {
    /// `YSEmote.dll` ordinal 1 version.
    pub version: u32,
    /// Methods implemented end-to-end.
    pub supported: &'static [&'static str],
    /// Methods accepted as state only.
    pub state_only: &'static [&'static str],
    /// Explicitly unsupported methods.
    pub unsupported: &'static [&'static str],
    /// Methods with no analogue in this host.
    pub not_applicable: &'static [&'static str],
}

static SUPPORTED: &[&str] = &[
    "Show",
    "Hide",
    "IsHidden",
    "SetMeshDivisionRatio",
    "GetMeshDivisionRatio",
    "SetQueuing",
    "GetQueuing",
    "SetHairScale",
    "GetHairScale",
    "SetPartsScale",
    "GetPartsScale",
    "SetBustScale",
    "GetBustScale",
    "SetCoord",
    "GetCoord",
    "SetScale",
    "GetScale",
    "SetRot",
    "GetRot",
    "SetColor",
    "GetColor",
    "SetGrayscale",
    "GetGrayscale",
    "SetVariable",
    "GetVariable",
    "SetVariableDiff",
    "GetVariableDiff",
    "CountVariables",
    "GetVariableLabelAt",
    "CountVariableFrameAt",
    "GetVariableFrameLabelAt",
    "GetVariableFrameValueAt",
    "CountMainTimelines",
    "GetMainTimelineLabelAt",
    "CountDiffTimelines",
    "GetDiffTimelineLabelAt",
    "CountPlayingTimelines",
    "GetPlayingTimelineLabelAt",
    "GetPlayingTimelineFlagsAt",
    "IsLoopTimeline",
    "GetTimelineTotalFrameCount",
    "PlayTimeline",
    "StopTimeline",
    "IsTimelinePlaying",
    "SetTimelineBlendRatio",
    "GetTimelineBlendRatio",
    "FadeInTimeline",
    "FadeOutTimeline",
    "Progress",
    "Skip",
    "Pass",
    "Step",
    "IsAnimating",
    "IsModified",
    "InitCore",
    "SetOuterForce",
    "GetOuterForce",
    "StartWind",
    "StopWind",
    "SetOuterRot",
    "GetOuterRot",
    "SetBlinkEnabled",
    "GetBlinkEnabled",
    "SetAsOriginalScale",
    "IsAsOriginalScale",
    "SetStereovisionEnabled",
    "GetStereovisionEnabled",
    "SetStereovisionVolume",
    "GetStereovisionVolume",
    "SetStereovisionParallaxRatio",
    "GetStereovisionParallaxRatio",
    "SetStereovisionRenderScreen",
    "GetStereovisionRenderScreen",
    "IsCharaProfileAvailable",
    "GetCharaHeight",
    "CountCharaProfiles",
    "GetCharaProfileLabelAt",
    "GetCharaProfile",
    "GetSuitableClearColor",
];

static STATE_ONLY: &[&str] = &[
    "SetSmoothing",
    "GetSmoothing",
    "SetMaskMode",
    "SetMaskRegionClipping",
    "SetProtectTranslucentTextureColor",
    "SetShaderModel",
    "SetMipMapEnabled",
    "SetMaxTextureSize",
];

static UNSUPPORTED: &[&str] = &["RenderToD3D9", "NativeSaveState"];

static NOT_APPLICABLE: &[&str] = &["AddRef", "Release", "Clone", "AssignState"];

/// Support ledger for the official-shaped facade.
pub static OFFICIAL_API_SUPPORT: std::sync::LazyLock<OfficialApiSupport> =
    std::sync::LazyLock::new(official_api_support);

/// Support ledger for the official-shaped facade.
pub fn official_api_support() -> OfficialApiSupport {
    OfficialApiSupport {
        version: OFFICIAL_INTERFACE_VERSION,
        supported: SUPPORTED,
        state_only: STATE_ONLY,
        unsupported: UNSUPPORTED,
        not_applicable: NOT_APPLICABLE,
    }
}

struct Target {
    texture: wgpu::Texture,
    width: u32,
    height: u32,
}

/// Kernel-facing player over Serica.
pub struct EmotePlayer {
    emote: SericaEmote,
    device: Option<wgpu::Device>,
    queue: Option<wgpu::Queue>,
    native: Option<NativeRenderer>,
    target: Option<Target>,
    canvas: [u32; 2],
    view: Option<ViewTransform>,
    #[allow(dead_code)]
    margin: f32,
    output_flip_x: bool,
    dirty: bool,
}

impl EmotePlayer {
    /// Load a CPU-only player from PSB bytes.
    pub fn from_bytes(
        bytes: &[u8],
        key: Option<u32>,
        motion: Option<&str>,
        options: EmotePlayerOptions,
    ) -> Result<Self, EmoteError> {
        let emote = SericaEmote::from_bytes(bytes, key)?;
        check_motion(&emote, motion)?;
        Self::new(emote, options)
    }

    /// Load a CPU-only player from a file.
    pub fn load(
        path: impl AsRef<std::path::Path>,
        key: Option<u32>,
        motion: Option<&str>,
        options: EmotePlayerOptions,
    ) -> Result<Self, EmoteError> {
        Self::from_bytes(&std::fs::read(path)?, key, motion, options)
    }

    /// Load a player that uploads frames to a host device.
    pub fn from_bytes_with_renderer(
        bytes: &[u8],
        key: Option<u32>,
        motion: Option<&str>,
        options: EmotePlayerOptions,
        device: wgpu::Device,
        queue: wgpu::Queue,
    ) -> Result<Self, EmoteError> {
        let emote = SericaEmote::from_bytes(bytes, key)?;
        check_motion(&emote, motion)?;
        Self::with_renderer(device, queue, emote, options)
    }

    /// CPU-only player.
    pub fn new(emote: SericaEmote, options: EmotePlayerOptions) -> Result<Self, EmoteError> {
        Self::build(emote, options, None, None)
    }

    /// Player that uploads to a host device.
    pub fn with_renderer(
        device: wgpu::Device,
        queue: wgpu::Queue,
        emote: SericaEmote,
        options: EmotePlayerOptions,
    ) -> Result<Self, EmoteError> {
        Self::build(emote, options, Some(device), Some(queue))
    }

    fn build(
        mut emote: SericaEmote,
        options: EmotePlayerOptions,
        device: Option<wgpu::Device>,
        queue: Option<wgpu::Queue>,
    ) -> Result<Self, EmoteError> {
        let canvas = [options.canvas[0].max(1), options.canvas[1].max(1)];
        emote.set_canvas(canvas);
        emote.show();
        let native = match (&device, &queue) {
            (Some(device), Some(queue)) => Some(NativeRenderer::new(device.clone(), queue.clone())),
            _ => None,
        };
        let mut player = Self {
            emote,
            device,
            queue,
            native,
            target: None,
            canvas,
            view: options.view,
            margin: options.margin.max(0.0),
            output_flip_x: false,
            dirty: true,
        };
        player.apply_view();
        Ok(player)
    }

    fn apply_view(&mut self) {
        let Some(view) = self.view else {
            return;
        };
        // ViewTransform maps model -> output as `p * scale + offset`.
        // Serica maps model -> output as `canvas/2 + coord + model * scale`
        // with an optional rotation. Convert the translation.
        let center = [self.canvas[0] as f32 * 0.5, self.canvas[1] as f32 * 0.5];
        let origin = self.emote.origin();
        self.emote.player_mut().set_scale(view.scale, 0.0, 0.0);
        self.emote.player_mut().set_rot(view.rotation, 0.0, 0.0);
        self.emote.player_mut().set_coord(
            view.offset[0] + origin[0] - center[0],
            view.offset[1] + origin[1] - center[1],
            0.0,
            0.0,
        );
    }

    /// Underlying Serica runtime.
    pub fn emote(&self) -> &SericaEmote {
        &self.emote
    }

    /// Mutable Serica runtime access.
    pub fn emote_mut(&mut self) -> &mut SericaEmote {
        &mut self.emote
    }

    /// Current canvas.
    pub fn canvas(&self) -> [u32; 2] {
        self.canvas
    }

    /// Set the canvas (`IEmotePlayer`/host rect).
    pub fn set_canvas(&mut self, width: u32, height: u32) {
        self.canvas = [width.max(1), height.max(1)];
        self.emote.set_canvas(self.canvas);
        self.apply_view();
        self.dirty = true;
    }

    /// Set the canvas from an array.
    pub fn set_canvas_array(&mut self, canvas: [u32; 2]) {
        self.set_canvas(canvas[0], canvas[1]);
    }

    /// Mirror the rendered frame horizontally before it is returned.
    ///
    /// The official YU-RIS E-mote view matrix negates `_11` in its D3D9
    /// projection (`FUN_004148e4`); the host uses this switch so the Serica
    /// canvas has the same left/right orientation as the official render
    /// target. Applied consistently on CPU and native GPU paths.
    pub fn set_output_flip_x(&mut self, flip: bool) {
        if self.output_flip_x != flip {
            self.output_flip_x = flip;
            self.dirty = true;
        }
    }

    /// Whether rendered frames are mirrored horizontally.
    pub const fn output_flip_x(&self) -> bool {
        self.output_flip_x
    }

    /// Explicit outer view.
    pub fn view(&self) -> Option<ViewTransform> {
        self.view
    }

    /// Set an explicit outer view.
    pub fn set_view(&mut self, view: Option<ViewTransform>) {
        self.view = view;
        self.apply_view();
        self.dirty = true;
    }

    /// Current view or identity.
    pub fn effective_view(&self) -> ViewTransform {
        self.view.unwrap_or_else(ViewTransform::identity)
    }

    /// Show the character.
    pub fn show(&mut self) {
        self.emote.show();
        self.dirty = true;
    }

    /// Hide the character.
    pub fn hide(&mut self) {
        self.emote.hide();
        self.dirty = true;
    }

    /// Whether hidden.
    pub fn is_hidden(&self) -> bool {
        self.emote.is_hidden()
    }

    /// Capability for YU-RIS.
    pub fn capability(&self) -> Capability {
        if self.device.is_some() {
            Capability::Ready
        } else {
            Capability::DataOnly
        }
    }

    /// Whether a GPU upload target exists.
    pub fn has_renderer(&self) -> bool {
        self.device.is_some()
    }

    /// Variable count.
    pub fn variable_count(&self) -> usize {
        self.emote.player().variable_count() as usize
    }

    /// Variable label.
    pub fn variable_label_at(&self, index: usize) -> Option<String> {
        self.emote.player().variable_label_at(index as u32)
    }

    /// Whether the model exposes a variable with this exact label.
    pub fn has_variable(&self, name: &str) -> bool {
        (0..self.variable_count())
            .any(|index| self.variable_label_at(index).as_deref() == Some(name))
    }

    /// Current variable value, if the model exposes the name.
    pub fn get_variable(&self, name: &str) -> Option<f32> {
        self.has_variable(name)
            .then(|| self.emote.player().get_variable(name))
    }

    /// Set a variable immediately.
    pub fn set_variable(&mut self, name: &str, value: f32) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_variable(name, value, 0.0, 0.0)?;
        self.dirty = true;
        Ok(())
    }

    /// Set a variable with a timed transition.
    pub fn set_variable_timed(
        &mut self,
        name: &str,
        value: f32,
        duration: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_variable(name, value, duration, easing)?;
        self.dirty = true;
        Ok(())
    }

    /// Apply a batch of immediate writes.
    pub fn set_variables<'a, I>(&mut self, values: I) -> Result<(), EmoteError>
    where
        I: IntoIterator<Item = (&'a str, f32)>,
    {
        let mut batch = BTreeMap::new();
        for (name, value) in values {
            batch.insert(name.to_owned(), f64::from(value));
        }
        self.emote.set_variables(&batch)?;
        self.dirty = true;
        Ok(())
    }

    /// Apply one recorded YU-RIS `EMOTE` state.
    ///
    /// Numeric parameters are passed through by name as PSB variables; the
    /// ERIS corpus uses `BUST`/`HAIR`/`PARTS`/`SMOOTH`, but any label the model
    /// exposes is accepted. `time_ms` follows the official handler conversion
    /// (`× 0.06`) and a zero time applies immediately. Parameters the model
    /// does not expose are reported, not coerced into unrelated official
    /// setters. String parameters that name a timeline are played; anything
    /// else stays recorded on the adapter.
    pub fn apply_yuris_emote(
        &mut self,
        state: &YurisEmote,
        time_ms: f32,
    ) -> Result<YurisEmoteApplication, EmoteError> {
        let ticks = if time_ms.is_finite() {
            (time_ms * 0.06).max(0.0)
        } else {
            0.0
        };
        let mut report = YurisEmoteApplication {
            applied_variables: Vec::new(),
            skipped_variables: Vec::new(),
            played_timelines: Vec::new(),
            skipped_strings: Vec::new(),
        };
        for (name, value) in state.variables() {
            if self.has_variable(name) {
                self.emote
                    .player_mut()
                    .set_variable(name, *value as f32, ticks, 0.0)?;
                report.applied_variables.push(name.clone());
            } else {
                report.skipped_variables.push(name.clone());
            }
        }
        if !report.applied_variables.is_empty() {
            self.dirty = true;
        }
        let timelines = self.emote.timeline_names();
        for (name, value) in state.strings() {
            if timelines.iter().any(|timeline| timeline == value) {
                self.play_timeline(value, 0)?;
                report.played_timelines.push(value.clone());
            } else {
                report.skipped_strings.push(format!("{name}={value}"));
            }
        }
        Ok(report)
    }

    /// Main timeline count.
    pub fn main_timeline_count(&self) -> usize {
        self.emote.player().main_timeline_count() as usize
    }

    /// Main timeline label.
    pub fn main_timeline_label_at(&self, index: usize) -> Option<String> {
        self.emote.player().main_timeline_label_at(index as u32)
    }

    /// Differential timeline count.
    pub fn diff_timeline_count(&self) -> usize {
        self.emote.player().diff_timeline_count() as usize
    }

    /// Differential timeline label.
    pub fn diff_timeline_label_at(&self, index: usize) -> Option<String> {
        self.emote.player().diff_timeline_label_at(index as u32)
    }

    /// Whether a timeline is playing.
    pub fn is_timeline_playing(&self, label: &str) -> bool {
        self.emote.is_timeline_playing(label)
    }

    /// Whether a timeline loops.
    pub fn is_loop_timeline(&self, label: &str) -> bool {
        self.emote.is_loop_timeline(label)
    }

    /// Total frames for a non-looping timeline.
    pub fn timeline_total_frame_count(&self, label: &str) -> Option<f32> {
        if self.emote.is_loop_timeline(label) {
            return None;
        }
        let total = self.emote.player().timeline_total_frame_count(label);
        (total > 0.0).then_some(total)
    }

    /// Play a timeline. Flags use the Serica bit set (0..7).
    pub fn play_timeline(&mut self, label: &str, flags: u32) -> Result<(), EmoteError> {
        self.play_timeline_mode(label, TimelinePlayMode::from_flags(flags))
    }

    /// Play with an explicit [`TimelinePlayMode`] (looping/flag control).
    pub fn play_timeline_mode(
        &mut self,
        label: &str,
        mode: TimelinePlayMode,
    ) -> Result<(), EmoteError> {
        if mode.flags & !7 != 0 {
            return Err(EmoteError::UnsupportedFeature(
                "IEmotePlayer::PlayTimeline flags",
            ));
        }
        self.emote.play_timeline_mode(label, mode)?;
        self.dirty = true;
        Ok(())
    }

    /// Play a timeline with an explicit looping mode.
    pub fn play_timeline_looping(&mut self, label: &str, looping: bool) -> Result<(), EmoteError> {
        self.emote.play_timeline(label, looping)?;
        self.dirty = true;
        Ok(())
    }

    /// Stop a timeline, or all when empty.
    pub fn stop_timeline(&mut self, label: &str) -> Result<(), EmoteError> {
        self.emote.stop_timeline(label)?;
        self.dirty = true;
        Ok(())
    }

    /// Advance native ticks.
    pub fn progress(&mut self, frames: f32) -> Result<(), EmoteError> {
        self.emote.advance_ticks(frames)?;
        self.dirty = true;
        Ok(())
    }

    /// Advance by seconds.
    pub fn update_seconds(&mut self, seconds: f32) -> Result<(), EmoteError> {
        self.progress(seconds * EMOTE_TICKS_PER_SECOND)
    }

    /// Advance by wall-clock milliseconds using the official YU-RIS clock
    /// rules (`FUN_0041aa70` + `FUN_00414b34`): real deltas up to 10000 ms are
    /// preserved; a larger delta becomes one 60 Hz tick (16.6666 ms).
    pub fn update_milliseconds(&mut self, milliseconds: f32) -> Result<(), EmoteError> {
        self.progress(official_update_ticks(milliseconds))
    }

    /// Backwards-compatible alias for [`Self::update_milliseconds`].
    ///
    /// The old 100 ms clamp was a bug: it discarded real wall-clock time on
    /// every stalled frame and made E-mote animations run slow.
    pub fn update_milliseconds_capped(&mut self, milliseconds: f32) -> Result<(), EmoteError> {
        self.update_milliseconds(milliseconds)
    }

    /// Whether any timeline is active.
    pub fn is_animating(&self) -> bool {
        self.emote.player().is_animating()
    }

    /// Whether the last frame was modified.
    pub fn is_modified(&self) -> bool {
        self.dirty || self.emote.player().is_modified()
    }

    /// Clear the modified flag.
    pub fn clear_modified(&mut self) {
        self.dirty = false;
    }

    /// Coordinate.
    pub fn get_coord(&self) -> [f32; 2] {
        let (x, y) = self.emote.player().coord();
        [x, y]
    }

    /// Set coordinate immediately.
    pub fn set_coord(&mut self, x: f32, y: f32) {
        self.emote.player_mut().set_coord(x, y, 0.0, 0.0);
        self.dirty = true;
    }

    /// Set a timed coordinate.
    pub fn set_coord_timed(&mut self, x: f32, y: f32, duration: f32, easing: f32) {
        self.emote.player_mut().set_coord(x, y, duration, easing);
        self.dirty = true;
    }

    /// Scale.
    pub fn get_scale(&self) -> f32 {
        self.emote.player().scale()
    }

    /// Set scale.
    pub fn set_scale(&mut self, scale: f32) {
        self.emote.player_mut().set_scale(scale, 0.0, 0.0);
        self.dirty = true;
    }

    /// Set a timed scale.
    pub fn set_scale_timed(&mut self, scale: f32, duration: f32, easing: f32) {
        self.emote.player_mut().set_scale(scale, duration, easing);
        self.dirty = true;
    }

    /// Rotation in radians.
    pub fn get_rot(&self) -> f32 {
        self.emote.player().rot()
    }

    /// Set rotation.
    pub fn set_rot(&mut self, radians: f32) {
        self.emote.player_mut().set_rot(radians, 0.0, 0.0);
        self.dirty = true;
    }

    /// Set a timed rotation.
    pub fn set_rot_timed(&mut self, radians: f32, duration: f32, easing: f32) {
        self.emote.player_mut().set_rot(radians, duration, easing);
        self.dirty = true;
    }

    /// Color.
    pub fn get_color(&self) -> u32 {
        self.emote.player().color()
    }

    /// `IEmotePlayer::SetColor`. A positive frame count starts a native
    /// transition; zero applies immediately.
    pub fn set_color(
        &mut self,
        rgba: u32,
        frame_count: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote.player_mut().set_color(rgba, frame_count, easing);
        self.dirty = true;
        Ok(())
    }

    /// Grayscale.
    pub fn get_grayscale(&self) -> f32 {
        self.emote.player().grayscale()
    }

    /// `IEmotePlayer::SetGrayscale`. A positive frame count starts a native
    /// transition; zero applies immediately.
    pub fn set_grayscale(
        &mut self,
        value: f32,
        frame_count: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_grayscale(value, frame_count, easing);
        self.dirty = true;
        Ok(())
    }

    /// Mesh tessellation ratio.
    pub fn set_mesh_division_ratio(&mut self, value: f32) {
        self.emote.player_mut().set_mesh_division_ratio(value);
        self.dirty = true;
    }

    /// Mesh tessellation ratio.
    pub fn mesh_division_ratio(&self) -> f32 {
        self.emote.player().mesh_division_ratio()
    }

    /// `IEmotePlayer::SetSmoothing`.
    pub fn set_smoothing(&mut self, state: bool) {
        self.emote.player_mut().set_smoothing(state);
        self.dirty = true;
    }

    /// `IEmotePlayer::GetSmoothing`.
    pub fn smoothing(&self) -> bool {
        self.emote.player().smoothing()
    }

    /// `IEmotePlayer::SetQueuing`.
    pub fn set_queuing(&mut self, state: bool) {
        self.emote.player_mut().set_queuing(state);
        self.dirty = true;
    }

    /// `IEmotePlayer::GetQueuing`.
    pub fn queuing(&self) -> bool {
        self.emote.player().queuing()
    }

    /// Hair scale.
    pub fn set_hair_scale(&mut self, value: f32) -> Result<(), EmoteError> {
        self.emote.player_mut().set_hair_scale(value);
        self.dirty = true;
        Ok(())
    }

    /// Hair scale getter.
    pub fn hair_scale(&self) -> f32 {
        self.emote.player().hair_scale()
    }

    /// Bust scale.
    pub fn set_bust_scale(&mut self, value: f32) -> Result<(), EmoteError> {
        self.emote.player_mut().set_bust_scale(value);
        self.dirty = true;
        Ok(())
    }

    /// Bust scale getter.
    pub fn bust_scale(&self) -> f32 {
        self.emote.player().bust_scale()
    }

    /// Parts scale.
    pub fn set_parts_scale(&mut self, value: f32) -> Result<(), EmoteError> {
        self.emote.player_mut().set_parts_scale(value);
        self.dirty = true;
        Ok(())
    }

    /// Parts scale getter.
    pub fn parts_scale(&self) -> f32 {
        self.emote.player().parts_scale()
    }

    /// Differential variable setter.
    pub fn set_variable_diff(
        &mut self,
        module: &str,
        name: &str,
        value: f32,
        duration: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_variable_diff(module, name, value, duration, easing)?;
        self.dirty = true;
        Ok(())
    }

    /// Differential variable getter. The native runtime always reports a
    /// value for a well-formed module/name pair.
    pub fn get_variable_diff(&self, module: &str, name: &str) -> Option<f32> {
        Some(self.emote.player().get_variable_diff(module, name))
    }

    /// `IEmotePlayer::CountVariableFrameAt`.
    pub fn variable_frame_count_at(&self, index: usize) -> Option<usize> {
        self.variable_label_at(index)?;
        let index = u32::try_from(index).ok()?;
        Some(self.emote.player().variable_frame_count(index) as usize)
    }

    /// `IEmotePlayer::GetVariableFrameLabelAt`.
    pub fn variable_frame_label_at(&self, index: usize, frame: usize) -> Option<String> {
        let count = self.variable_frame_count_at(index)?;
        if frame >= count {
            return None;
        }
        self.emote
            .player()
            .variable_frame_label_at(index as u32, frame as u32)
    }

    /// `IEmotePlayer::GetVariableFrameValueAt`.
    pub fn variable_frame_value_at(&self, index: usize, frame: usize) -> Option<f32> {
        let count = self.variable_frame_count_at(index)?;
        if frame >= count {
            return None;
        }
        Some(
            self.emote
                .player()
                .variable_frame_value_at(index as u32, frame as u32),
        )
    }

    /// Active timeline count.
    pub fn playing_timeline_count(&self) -> usize {
        self.emote.player().playing_timeline_count() as usize
    }

    /// Active timeline label.
    pub fn playing_timeline_label_at(&self, index: usize) -> Option<String> {
        if index >= self.playing_timeline_count() {
            return None;
        }
        self.emote.player().playing_timeline_label_at(index as u32)
    }

    /// Active timeline flags.
    pub fn playing_timeline_flags_at(&self, index: usize) -> Option<u32> {
        if index >= self.playing_timeline_count() {
            return None;
        }
        Some(self.emote.player().playing_timeline_flags_at(index as u32))
    }

    /// Timeline blend ratio.
    pub fn set_timeline_blend_ratio(
        &mut self,
        label: &str,
        ratio: f32,
        duration: f32,
        easing: f32,
        stop: bool,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_timeline_blend_ratio(label, ratio, duration, easing, stop)?;
        self.dirty = true;
        Ok(())
    }

    /// Timeline blend ratio getter.
    pub fn timeline_blend_ratio(&self, label: &str) -> f32 {
        self.emote.player().timeline_blend_ratio(label)
    }

    /// Fade a timeline in.
    pub fn fade_in_timeline(
        &mut self,
        label: &str,
        frames: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .fade_in_timeline(label, frames, easing)?;
        self.dirty = true;
        Ok(())
    }

    /// Fade a timeline out.
    pub fn fade_out_timeline(
        &mut self,
        label: &str,
        frames: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .fade_out_timeline(label, frames, easing)?;
        self.dirty = true;
        Ok(())
    }

    /// Timed color.
    pub fn set_color_timed(&mut self, rgba: u32, duration: f32, easing: f32) {
        self.emote
            .player_mut()
            .set_color_timed(rgba, duration, easing);
        self.dirty = true;
    }

    /// Timed grayscale.
    pub fn set_grayscale_timed(&mut self, value: f32, duration: f32, easing: f32) {
        self.emote
            .player_mut()
            .set_grayscale_timed(value, duration, easing);
        self.dirty = true;
    }

    /// Outer rotation.
    pub fn set_outer_rot(&mut self, radians: f32, duration: f32, easing: f32) {
        self.emote
            .player_mut()
            .set_outer_rot(radians, duration, easing);
        self.dirty = true;
    }

    /// Outer rotation getter.
    pub fn get_outer_rot(&self) -> f32 {
        self.emote.player().outer_rot()
    }

    /// `IEmotePlayer::SetOuterForce`.
    pub fn set_outer_force(
        &mut self,
        label: &str,
        x: f32,
        y: f32,
        frame_count: f32,
        easing: f32,
    ) -> Result<(), EmoteError> {
        self.emote
            .player_mut()
            .set_outer_force(label, x, y, frame_count, easing)?;
        self.dirty = true;
        Ok(())
    }

    /// `IEmotePlayer::GetOuterForce`.
    pub fn get_outer_force(&self, label: &str) -> [f32; 2] {
        let (x, y) = self.emote.player().outer_force(label);
        [x, y]
    }

    /// `IEmotePlayer::StartWind`.
    pub fn start_wind(&mut self, start: f32, goal: f32, speed: f32, pow_min: f32, pow_max: f32) {
        self.emote
            .player_mut()
            .start_wind(start, goal, speed, pow_min, pow_max);
        self.dirty = true;
    }

    /// `IEmotePlayer::StopWind`.
    pub fn stop_wind(&mut self) {
        self.emote.player_mut().stop_wind();
        self.dirty = true;
    }

    /// Original-scale flag.
    pub fn set_as_original_scale(&mut self, enabled: bool) {
        self.emote.player_mut().set_as_original_scale(enabled);
        self.dirty = true;
    }

    /// Original-scale flag getter.
    pub fn is_as_original_scale(&self) -> bool {
        self.emote.player().is_as_original_scale()
    }

    /// Official `GetState` subset.
    pub fn get_state(&self, name: &str) -> f32 {
        self.emote.player().get_state(name)
    }

    /// `IEmotePlayer::GetSuitableClearColor` (`0xRRGGBBAA`).
    pub fn suitable_clear_color(&self) -> u32 {
        self.emote.player().suitable_clear_color()
    }

    /// `IEmotePlayer::SetBlinkEnabled`.
    pub fn set_blink_enabled(&mut self, enabled: bool) {
        self.emote.player_mut().set_blink_enabled(enabled);
        self.dirty = true;
    }

    /// `IEmotePlayer::GetBlinkEnabled`.
    pub fn blink_enabled(&self) -> bool {
        self.emote.player().blink_enabled()
    }

    /// `IEmotePlayer::SetStereovisionEnabled`.
    pub fn set_stereovision_enabled(&mut self, enabled: bool) -> Result<(), EmoteError> {
        self.emote.player_mut().set_stereovision_enabled(enabled);
        self.dirty = true;
        Ok(())
    }

    /// `IEmotePlayer::GetStereovisionEnabled`.
    pub fn stereovision_enabled(&self) -> bool {
        self.emote.player().stereovision_enabled()
    }

    /// Backwards-compatible alias for [`Self::stereovision_enabled`].
    pub fn get_stereovision_enabled(&self) -> bool {
        self.stereovision_enabled()
    }

    /// Native stereovision volume (`SetStereovisionVolume`).
    pub fn set_stereovision_volume(&mut self, value: f32) {
        self.emote.player_mut().set_stereovision_volume(value);
        self.dirty = true;
    }

    /// Native stereovision volume getter.
    pub fn get_stereovision_volume(&self) -> f32 {
        self.emote.player().stereovision_volume()
    }

    /// Native stereovision level. The official header calls the same control
    /// `SetStereovisionVolume`; this alias keeps the older name.
    pub fn set_stereovision_level(&mut self, level: f32) -> Result<(), EmoteError> {
        self.set_stereovision_volume(level);
        Ok(())
    }

    /// Native stereovision level.
    pub fn stereovision_level(&self) -> f32 {
        self.get_stereovision_volume()
    }

    /// Native stereovision parallax (`SetStereovisionParallaxRatio`). The old
    /// facade called this control `fov`; both names address the same value.
    pub fn set_stereovision_parallax(&mut self, value: f32) {
        self.emote.player_mut().set_stereovision_parallax(value);
        self.dirty = true;
    }

    /// Native stereovision parallax getter.
    pub fn get_stereovision_parallax(&self) -> f32 {
        self.emote.player().stereovision_parallax()
    }

    /// Native stereovision FOV (alias of the parallax ratio).
    pub fn set_stereovision_fov(&mut self, fov: f32) -> Result<(), EmoteError> {
        self.set_stereovision_parallax(fov);
        Ok(())
    }

    /// Native stereovision FOV.
    pub fn stereovision_fov(&self) -> f32 {
        self.get_stereovision_parallax()
    }

    /// Stereovision screen.
    pub fn set_stereovision_screen(&mut self, screen: u32) {
        self.emote.player_mut().set_stereovision_screen(screen);
        self.dirty = true;
    }

    /// Stereovision screen getter.
    pub fn get_stereovision_screen(&self) -> u32 {
        self.emote.player().stereovision_screen()
    }

    /// `IEmotePlayer::SetStereovisionRenderScreen`.
    pub fn set_stereovision_render_screen(&mut self, index: usize) -> Result<(), EmoteError> {
        let screen = u32::try_from(index).map_err(|_| {
            EmoteError::UnsupportedFeature("IEmotePlayer::SetStereovisionRenderScreen range")
        })?;
        self.set_stereovision_screen(screen);
        Ok(())
    }

    /// `IEmotePlayer::GetStereovisionRenderScreen`.
    pub fn stereovision_render_screen(&self) -> usize {
        self.get_stereovision_screen() as usize
    }

    /// Character profile availability.
    pub fn is_chara_profile_available(&self) -> bool {
        self.emote.player().chara_profile_available()
    }

    /// `IEmotePlayer::GetCharaHeight`; `None` when the model has no profile.
    pub fn chara_height(&self) -> Option<f32> {
        self.emote
            .player()
            .chara_profile_available()
            .then(|| self.emote.player().chara_height())
    }

    /// `IEmotePlayer::CountCharaProfiles`.
    pub fn chara_profile_count(&self) -> usize {
        self.emote.player().chara_profile_count() as usize
    }

    /// `IEmotePlayer::GetCharaProfileLabelAt`.
    pub fn chara_profile_label_at(&self, index: usize) -> Option<String> {
        if index >= self.chara_profile_count() {
            return None;
        }
        self.emote.player().chara_profile_label_at(index as u32)
    }

    /// `IEmotePlayer::GetCharaProfile`; unknown labels stay explicit.
    pub fn chara_profile(&self, key: &str) -> Option<f32> {
        let known = (0..self.chara_profile_count())
            .filter_map(|index| self.emote.player().chara_profile_label_at(index as u32))
            .any(|label| label == key);
        known.then(|| self.emote.player().chara_profile(key))
    }

    /// Restore a captured state blob.
    pub fn restore_state(&mut self, data: &[u8]) -> Result<(), EmoteError> {
        self.emote.player_mut().restore_state(data)?;
        self.dirty = true;
        Ok(())
    }

    /// Recreate the core.
    pub fn init_core(&mut self) {
        self.emote.player_mut().init_core();
        self.dirty = true;
    }

    /// Finish non-looping timelines.
    pub fn skip(&mut self) -> Result<(), EmoteError> {
        self.emote.player_mut().skip();
        self.dirty = true;
        Ok(())
    }

    /// Advance through non-looping timelines.
    pub fn pass(&mut self) -> Result<(), EmoteError> {
        self.emote.player_mut().pass();
        self.dirty = true;
        Ok(())
    }

    /// Step one frame.
    pub fn step(&mut self) {
        self.emote.player_mut().step();
        self.dirty = true;
    }

    /// Render the current pose to CPU pixels.
    pub fn render_cpu(&mut self) -> Result<(RenderImage, SoftStats), EmoteError> {
        let frame = self.emote.render_cpu(self.canvas)?;
        let visible = frame.visible_pixels();
        let mut image = RenderImage {
            width: frame.width,
            height: frame.height,
            rgba8: frame.pixels,
        };
        if self.output_flip_x {
            flip_rgba_horizontal(&mut image);
        }
        let stats = SoftStats {
            covered: visible,
            ..SoftStats::default()
        };
        Ok((image, stats))
    }

    fn ensure_target(&mut self, width: u32, height: u32) {
        let needs = self
            .target
            .as_ref()
            .is_none_or(|target| target.width != width || target.height != height);
        if !needs {
            return;
        }
        let device = self
            .device
            .as_ref()
            .expect("ensure_target is only called with a device");
        let texture = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("yu-emote serica frame"),
            size: wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: TARGET_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::RENDER_ATTACHMENT
                | wgpu::TextureUsages::COPY_DST
                | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        self.target = Some(Target {
            texture,
            width,
            height,
        });
    }

    /// Render the current pose into a caller-owned texture.
    ///
    /// `clear` replaces the plan clear color on the native path. A layer
    /// compositor normally passes `Some([0, 0, 0, 0])` so only character
    /// pixels reach the target. The CPU fallback keeps the compositor's
    /// authored clear color.
    pub fn render_to(
        &mut self,
        target: &wgpu::Texture,
        clear: Option<[u8; 4]>,
    ) -> Result<GpuStats, EmoteError> {
        if self.device.is_none() {
            return Err(EmoteError::NotReady(Capability::DataOnly));
        }
        let plan = self
            .emote
            .player()
            .prepare_plan(self.canvas[0], self.canvas[1])?;
        if target.width() != plan.width() || target.height() != plan.height() {
            return Err(EmoteError::Gpu(format!(
                "target {}x{} does not match plan {}x{}",
                target.width(),
                target.height(),
                plan.width(),
                plan.height()
            )));
        }
        if let Some(native) = self.native.as_mut() {
            native.set_flip_x(self.output_flip_x);
            match native.render_with_clear(&plan, target, clear) {
                Ok(stats) => {
                    self.dirty = false;
                    return Ok(stats);
                }
                Err(NativeError::Unsupported(_reason)) => {
                    // Fall through to the CPU compositor and upload path.
                }
                Err(NativeError::Gpu(message)) => return Err(EmoteError::Gpu(message)),
            }
        }
        let (image, _stats) = self.render_cpu()?;
        if image.width != target.width() || image.height != target.height() {
            return Err(EmoteError::Gpu(format!(
                "CPU frame {}x{} does not match target {}x{}",
                image.width,
                image.height,
                target.width(),
                target.height()
            )));
        }
        self.upload_image(target, &image)?;
        self.dirty = false;
        Ok(GpuStats::default())
    }

    /// Render and upload to the host device.
    pub fn render(&mut self) -> Result<GpuFrame, EmoteError> {
        if self.device.is_none() {
            return Err(EmoteError::NotReady(Capability::DataOnly));
        }
        if self.native.is_some() {
            let trace = std::env::var_os("YURIS_GPU_TRACE").is_some();
            let plan_started = std::time::Instant::now();
            let plan = self
                .emote
                .player()
                .prepare_plan(self.canvas[0], self.canvas[1])?;
            if trace {
                eprintln!("prepare plan: {:?}", plan_started.elapsed());
            }
            self.ensure_target(plan.width(), plan.height());
            let target = self
                .target
                .as_ref()
                .ok_or_else(|| EmoteError::Gpu("no native render target".to_owned()))?;
            let native = self
                .native
                .as_mut()
                .ok_or_else(|| EmoteError::Gpu("no native renderer".to_owned()))?;
            native.set_flip_x(self.output_flip_x);
            match native.render(&plan, &target.texture) {
                Ok(stats) => {
                    let view = target
                        .texture
                        .create_view(&wgpu::TextureViewDescriptor::default());
                    self.dirty = false;
                    return Ok(GpuFrame {
                        view,
                        width: plan.width(),
                        height: plan.height(),
                        stats,
                    });
                }
                Err(NativeError::Unsupported(_reason)) => {
                    // Fall through to the CPU compositor and upload path. The
                    // returned stats have `native == false`, so callers can tell
                    // which path produced the frame.
                }
                Err(NativeError::Gpu(message)) => return Err(EmoteError::Gpu(message)),
            }
        }
        let (image, _stats) = self.render_cpu()?;
        self.ensure_target(image.width, image.height);
        let target = self
            .target
            .as_ref()
            .ok_or_else(|| EmoteError::Gpu("no Serica upload target".to_owned()))?;
        self.upload_image(&target.texture, &image)?;
        let view = target
            .texture
            .create_view(&wgpu::TextureViewDescriptor::default());
        self.dirty = false;
        Ok(GpuFrame {
            view,
            width: image.width,
            height: image.height,
            stats: GpuStats::default(),
        })
    }

    fn upload_image(&self, target: &wgpu::Texture, image: &RenderImage) -> Result<(), EmoteError> {
        let queue = self
            .queue
            .as_ref()
            .ok_or(EmoteError::NotReady(Capability::DataOnly))?;
        let unpadded = image.width as usize * 4;
        let alignment = wgpu::COPY_BYTES_PER_ROW_ALIGNMENT as usize;
        let padded = unpadded.div_ceil(alignment) * alignment;
        let padded_buffer: Vec<u8>;
        let (bytes, row_bytes) = if padded == unpadded {
            (image.rgba8.as_slice(), unpadded)
        } else {
            padded_buffer = {
                let mut buffer = vec![0u8; padded * image.height as usize];
                for row in 0..image.height as usize {
                    let source = &image.rgba8[row * unpadded..(row + 1) * unpadded];
                    buffer[row * padded..row * padded + unpadded].copy_from_slice(source);
                }
                buffer
            };
            (padded_buffer.as_slice(), padded)
        };
        queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture: target,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            bytes,
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(row_bytes as u32),
                rows_per_image: Some(image.height),
            },
            wgpu::Extent3d {
                width: image.width,
                height: image.height,
                depth_or_array_layers: 1,
            },
        );
        Ok(())
    }

    /// Read a rendered frame back to RGBA8.
    pub fn read_frame(&self, frame: &GpuFrame) -> Result<Vec<u8>, EmoteError> {
        let target = self
            .target
            .as_ref()
            .ok_or_else(|| EmoteError::Gpu("no rendered target".to_owned()))?;
        self.read_texture(&target.texture, frame.width, frame.height)
    }

    /// Read any compatible texture back to tightly packed RGBA8.
    pub fn read_texture(
        &self,
        texture: &wgpu::Texture,
        width: u32,
        height: u32,
    ) -> Result<Vec<u8>, EmoteError> {
        let unpadded = u64::from(width) * 4;
        let alignment = u64::from(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT);
        let padded = unpadded.div_ceil(alignment) * alignment;
        let device = self
            .device
            .as_ref()
            .ok_or(EmoteError::NotReady(Capability::DataOnly))?;
        let queue = self
            .queue
            .as_ref()
            .ok_or(EmoteError::NotReady(Capability::DataOnly))?;
        let buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("yu-emote serica readback"),
            size: padded * u64::from(height),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("yu-emote serica readback"),
        });
        encoder.copy_texture_to_buffer(
            wgpu::TexelCopyTextureInfo {
                texture,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            wgpu::TexelCopyBufferInfo {
                buffer: &buffer,
                layout: wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(padded as u32),
                    rows_per_image: Some(height),
                },
            },
            wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
        );
        queue.submit(Some(encoder.finish()));
        let slice = buffer.slice(..);
        let (sender, receiver) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |result| {
            let _ = sender.send(result);
        });
        device
            .poll(wgpu::PollType::wait_indefinitely())
            .map_err(|error| EmoteError::Gpu(format!("poll: {error}")))?;
        receiver
            .recv()
            .map_err(|_| EmoteError::Gpu("readback callback lost".to_owned()))?
            .map_err(|error| EmoteError::Gpu(format!("map: {error}")))?;
        let mapped = slice
            .get_mapped_range()
            .map_err(|error| EmoteError::Gpu(format!("mapped range: {error}")))?;
        let mut rgba = Vec::with_capacity((unpadded * u64::from(height)) as usize);
        for row in 0..height as usize {
            let start = row * padded as usize;
            rgba.extend_from_slice(&mapped[start..start + unpadded as usize]);
        }
        drop(mapped);
        buffer.unmap();
        Ok(rgba)
    }

    /// Decoded texture pages keyed by atlas index.
    pub fn textures(&self) -> Result<BTreeMap<u32, DecodedTexture>, EmoteError> {
        self.emote.textures()
    }

    /// Serica owns the atlases; releasing them is a no-op for now.
    pub fn release_decoded_textures(&mut self) {}

    /// Seek a timeline by restarting and advancing.
    pub fn set_timeline_time(&mut self, label: &str, ticks: f32) -> Result<(), EmoteError> {
        let looping = self.emote.is_loop_timeline(label);
        self.emote.stop_timeline("")?;
        self.emote.play_timeline(label, looping)?;
        self.emote.advance_ticks(ticks.max(0.0))?;
        self.dirty = true;
        Ok(())
    }
}

fn flip_rgba_horizontal(image: &mut RenderImage) {
    let width = image.width as usize;
    if width < 2 || image.height == 0 {
        return;
    }
    let row_bytes = width * 4;
    for y in 0..image.height as usize {
        let row = &mut image.rgba8[y * row_bytes..(y + 1) * row_bytes];
        let mut x = 0usize;
        while x < width / 2 {
            let mirror = width - 1 - x;
            let (left, right) = row.split_at_mut(mirror * 4);
            left[x * 4..x * 4 + 4].swap_with_slice(&mut right[..4]);
            x += 1;
        }
    }
}

#[cfg(test)]
mod update_clock_tests {
    use super::*;

    #[test]
    fn frame_delta_above_100ms_is_not_discarded() {
        // 150 ms must advance 9 native ticks, not the old 6.
        assert!((official_update_ticks(150.0) - 9.0).abs() < 1e-5);
        assert!((official_update_ticks(100.0) - 6.0).abs() < 1e-5);
        assert!((official_update_ticks(16.6666) - 0.999996).abs() < 1e-4);
    }

    #[test]
    fn huge_delta_resets_to_one_tick() {
        // Official FUN_0041aa70: dt > 10000.0f -> 16.6666f (one 60 Hz tick).
        assert!((official_update_ticks(10000.0) - 600.0).abs() < 1e-3);
        assert!((official_update_ticks(10000.1) - 0.999996).abs() < 1e-4);
        assert!((official_update_ticks(1_000_000.0) - 0.999996).abs() < 1e-4);
    }

    #[test]
    fn non_finite_or_negative_delta_does_not_move() {
        assert_eq!(official_update_ticks(f32::NAN), 0.0);
        assert_eq!(official_update_ticks(f32::INFINITY), 0.0);
        assert_eq!(official_update_ticks(-16.0), 0.0);
    }

    #[test]
    fn output_flip_mirrors_each_scanline() {
        let mut image = RenderImage {
            width: 3,
            height: 2,
            rgba8: vec![
                1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,
                24,
            ],
        };
        flip_rgba_horizontal(&mut image);
        assert_eq!(
            image.rgba8,
            vec![
                9, 10, 11, 12, 5, 6, 7, 8, 1, 2, 3, 4, 21, 22, 23, 24, 17, 18, 19, 20, 13, 14, 15,
                16,
            ]
        );
    }
}
