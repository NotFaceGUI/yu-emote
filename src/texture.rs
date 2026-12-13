//! Decoded texture page type.
//!
//! PSB texture decoding now lives in Serica. This module keeps the plain RGBA8
//! page type used by the CLI, player facade and kernel host.

/// A decoded texture page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DecodedTexture {
    /// Width in pixels.
    pub width: u32,
    /// Height in pixels.
    pub height: u32,
    /// Tightly packed RGBA8 pixels, `width * height * 4` bytes.
    pub rgba8: Vec<u8>,
}

impl DecodedTexture {
    /// Number of pixels.
    pub fn pixel_count(&self) -> usize {
        self.width as usize * self.height as usize
    }

    /// Expected byte length.
    pub fn byte_len(&self) -> usize {
        self.pixel_count() * 4
    }
}
