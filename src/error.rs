//! Error type for `yu-emote`.

use std::io;

use thiserror::Error;

/// Errors returned by `yu-emote`.
#[derive(Debug, Error)]
pub enum EmoteError {
    /// An I/O error occurred while reading or writing.
    #[error("I/O: {0}")]
    Io(#[from] io::Error),

    /// The Serica core rejected a call.
    #[error("Serica: {0}")]
    Serica(#[from] serica_sys::Error),

    /// A model does not contain the requested motion.
    #[error("unknown motion `{0}`")]
    UnknownMotion(String),

    /// A model does not contain the requested timeline.
    #[error("unknown timeline `{0}`")]
    UnknownTimeline(String),

    /// A model does not contain the requested variable.
    #[error("unknown variable `{0}`")]
    UnknownVariable(String),

    /// A texture page uses a format this build cannot decode.
    #[error("unsupported texture format `{format}`")]
    UnsupportedTextureFormat {
        /// Format name from `source/tex#N/texture/type`.
        format: String,
    },

    /// A texture page references no resource, or the index is out of range.
    #[error("texture page `{page}` has no resource (index {index:?})")]
    TextureResourceMissing {
        /// Page name (`tex#0`, ...).
        page: String,
        /// Referenced resource index.
        index: Option<usize>,
    },

    /// The resource length does not match the declared dimensions.
    #[error("texture {width}x{height} needs {expected} bytes, resource has {actual}")]
    TextureSizeMismatch {
        /// Declared width.
        width: u32,
        /// Declared height.
        height: u32,
        /// Expected byte count.
        expected: usize,
        /// Actual byte count.
        actual: usize,
    },

    /// The declared dimensions overflow `usize`.
    #[error("texture dimensions {width}x{height} overflow")]
    TextureSizeOverflow {
        /// Declared width.
        width: u32,
        /// Declared height.
        height: u32,
    },

    /// The GPU renderer could not be created or read back.
    #[error("GPU: {0}")]
    Gpu(String),

    /// A parameter was used with a type the adapter does not understand.
    #[error("unsupported type for E-mote parameter `{name}`")]
    UnsupportedParameterType {
        /// Parameter name as it appears in the YU-RIS command table.
        name: String,
    },

    /// An `EMOTEINFO` field has no evidence-backed semantics yet.
    #[error("unsupported EMOTEINFO field `{0}`")]
    UnsupportedInfo(String),

    /// A command addressed a player/layer that is not registered.
    #[error("unknown E-mote player `{0}`")]
    UnknownPlayer(String),

    /// An official SDK method exists but is not implemented by this backend.
    #[error("unsupported official API feature: {0}")]
    UnsupportedFeature(&'static str),

    /// The adapter is not allowed to advance animation yet.
    #[error("E-mote runtime is not ready (capability: {0})")]
    NotReady(crate::yuris::Capability),
}
