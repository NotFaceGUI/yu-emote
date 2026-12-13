//! # yu-emote
//!
//! E-mote (EMT/PSB) runtime and YU-RIS adapter.
//!
//! E-mote is a 2D character-animation middleware by M2 Co., Ltd. YU-RIS games
//! load E-mote models through an optional plugin (`YSEmote.dll` →
//! `emotedriver.dll`). This crate provides the YU-RIS-facing pieces:
//!
//! - [`serica`]: Serica-backed model/player wrapper, PSB v2/v3/v4 loading,
//!   timelines, variables and the CPU compositor;
//! - [`runtime`]: the [`Emote`] alias, [`TimelinePlayMode`] and the native
//!   tick rate;
//! - [`soft`]: `RenderImage`, statistics and the host camera transform;
//! - [`gpu`]: wgpu frame types and the headless device helper;
//! - [`player`]: official `IEmoteDevice`/`IEmotePlayer`-shaped facade for the
//!   YU-RIS kernel (device/player state, timelines, progress, native render);
//! - [`texture`]: decoded texture-page data;
//! - [`yuris`]: YU-RIS `EMOTE` parameter recording, capability reporting,
//!   suspension and dirty-frame tracking.
//!
//! ## Runtime ownership
//!
//! The animation core is the vendored
//! [`Serica`](https://github.com/PorisRora/Serica) C++17 runtime under
//! `vendor/serica` (GPL-3.0-or-later), reached through the safe
//! `serica-sys` bridge. `yu-emote` itself keeps `#![forbid(unsafe_code)]`.
//! [`player::EmotePlayer::render`] executes Serica's `GpuFramePlan` natively on
//! the host's `wgpu` device; [`serica::SericaEmote::render_cpu`] remains the
//! deterministic CPU oracle.
//!
//! Vendor provenance and local fixes are documented in
//! `vendor/serica/PROVENANCE.md`. See `NOTICE` and `README.md` for licensing;
//! the combined crate is GPL-3.0-or-later because it embeds Serica.
//!
//! ## Example
//!
//! ```no_run
//! use yu_emote::{Emote, TimelinePlayMode};
//!
//! let mut emote = Emote::load("model.psb", None)?;
//! emote.play_timeline_mode("idle", TimelinePlayMode::LOOP)?;
//! emote.advance_ticks(1.0)?;
//!
//! let frame = emote.render_cpu([900, 1400])?;
//! # let _ = frame;
//! # Ok::<(), Box<dyn std::error::Error>>(())
//! ```

#![forbid(unsafe_code)]
#![warn(missing_docs)]

pub mod error;
pub mod gpu;
mod gpu_native;
pub mod key_search;
pub mod player;
pub mod runtime;
pub mod serica;
pub mod soft;
pub mod stage;
pub mod texture;
pub mod yuris;

pub use error::EmoteError;
pub use gpu::{GpuFrame, GpuStats, TARGET_FORMAT};
pub use player::{
    EmoteDevice, EmoteDeviceOptions, EmoteMaskMode, EmotePlayer, EmotePlayerOptions,
    OFFICIAL_API_SUPPORT, OFFICIAL_INTERFACE_VERSION, OfficialApiSupport, OfficialSupport,
    ShaderModel, YurisEmoteApplication, official_api_support,
};
pub use runtime::{EMOTE_TICKS_PER_SECOND, Emote, TimelinePlayMode};
pub use serica::{CpuFrame, SericaEmote};
pub use stage::{EmoteInfoAnswer, EmoteStage, EmoteStageReport};
pub use texture::DecodedTexture;
pub use yuris::{
    Capability, EmoteAction, EmoteArg, EmoteConfig, EmoteInfoRequest, EmoteRequest, YurisEmote,
};

/// Crate version.
pub const VERSION: &str = env!("CARGO_PKG_VERSION");
