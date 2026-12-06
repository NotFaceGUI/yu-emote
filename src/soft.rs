//! Presentation types shared by the CLI and the Serica player facade.
//!
//! The CPU rasterizer has been removed. Serica's compositor produces
//! [`RenderImage`] pixels; this module keeps the public image/stats types and
//! the affine [`ViewTransform`] used to describe a host camera.

use serde::Serialize;

/// Rendered RGBA8 image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RenderImage {
    /// Output width.
    pub width: u32,
    /// Output height.
    pub height: u32,
    /// Tightly packed RGBA8 pixels, `width * height * 4` bytes.
    pub rgba8: Vec<u8>,
}

impl RenderImage {
    /// Number of pixels.
    pub fn pixel_count(&self) -> usize {
        self.width as usize * self.height as usize
    }

    /// Borrow one pixel as RGBA.
    pub fn pixel(&self, x: u32, y: u32) -> Option<[u8; 4]> {
        if x >= self.width || y >= self.height {
            return None;
        }
        let index = (y as usize * self.width as usize + x as usize) * 4;
        Some([
            self.rgba8[index],
            self.rgba8[index + 1],
            self.rgba8[index + 2],
            self.rgba8[index + 3],
        ])
    }

    /// Number of pixels with non-zero alpha.
    pub fn covered_pixels(&self) -> usize {
        self.rgba8
            .chunks_exact(4)
            .filter(|pixel| pixel[3] > 0)
            .count()
    }

    /// Bounding box of non-zero alpha pixels (`left, top, right, bottom`).
    pub fn coverage_bbox(&self) -> Option<(u32, u32, u32, u32)> {
        let mut min_x = self.width;
        let mut min_y = self.height;
        let mut max_x = 0u32;
        let mut max_y = 0u32;
        let mut any = false;
        for y in 0..self.height {
            for x in 0..self.width {
                let index = (y as usize * self.width as usize + x as usize) * 4;
                if self.rgba8[index + 3] > 0 {
                    any = true;
                    min_x = min_x.min(x);
                    min_y = min_y.min(y);
                    max_x = max_x.max(x);
                    max_y = max_y.max(y);
                }
            }
        }
        any.then_some((min_x, min_y, max_x + 1, max_y + 1))
    }
}

/// Counters describing what the compositor consumed.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize)]
pub struct SoftStats {
    /// Color draw items visited.
    pub items: usize,
    /// Triangles rasterized.
    pub triangles: usize,
    /// Pixels touched by at least one triangle.
    pub covered: usize,
    /// Items with a non-default blend mode.
    pub non_default_blend: usize,
    /// Items with at least one stencil owner.
    pub masked_items: usize,
    /// Mask source items rasterized.
    pub mask_sources: usize,
    /// Items whose texture resource was unavailable.
    pub missing_textures: usize,
    /// Items skipped because they need feedback history.
    pub feedback: usize,
}

/// Presentation transform applied to model points before compositing.
///
/// `screen = rotate(model * scale) + offset`.
#[derive(Debug, Clone, Copy, PartialEq, Serialize)]
pub struct ViewTransform {
    /// Uniform scale.
    pub scale: f32,
    /// Rotation in radians (clockwise in screen coordinates).
    pub rotation: f32,
    /// Translation in output pixels.
    pub offset: [f32; 2],
}

impl Default for ViewTransform {
    fn default() -> Self {
        Self::identity()
    }
}

impl ViewTransform {
    /// No transform.
    pub const fn identity() -> Self {
        Self {
            scale: 1.0,
            rotation: 0.0,
            offset: [0.0, 0.0],
        }
    }

    /// Official player transform: scale/rotate around `center`, then translate
    /// by `coord`.
    pub fn player(center: [f32; 2], coord: [f32; 2], scale: f32, rotation_radians: f32) -> Self {
        let (sin, cos) = rotation_radians.sin_cos();
        let cx = center[0] * scale;
        let cy = center[1] * scale;
        Self {
            scale,
            rotation: rotation_radians,
            offset: [
                coord[0] - (cx * cos - cy * sin),
                coord[1] - (cx * sin + cy * cos),
            ],
        }
    }

    /// Compose two transforms: apply `self` first, then `outer`.
    pub fn compose(self, outer: Self) -> Self {
        let scaled = [self.offset[0] * outer.scale, self.offset[1] * outer.scale];
        let translated = outer.apply_unscaled(scaled);
        Self {
            scale: self.scale * outer.scale,
            rotation: self.rotation + outer.rotation,
            offset: translated,
        }
    }

    fn apply_unscaled(self, point: [f32; 2]) -> [f32; 2] {
        let (sin, cos) = self.rotation.sin_cos();
        [
            point[0] * cos - point[1] * sin + self.offset[0],
            point[0] * sin + point[1] * cos + self.offset[1],
        ]
    }

    /// Fit model-space bounds into a canvas with a pixel margin.
    pub fn fit_bounds(bounds: ([f32; 2], [f32; 2]), canvas: [u32; 2], margin: f32) -> Self {
        let (min, max) = bounds;
        let width = (max[0] - min[0]).max(1.0);
        let height = (max[1] - min[1]).max(1.0);
        let available_w = (canvas[0].max(1) as f32 - margin * 2.0).max(1.0);
        let available_h = (canvas[1].max(1) as f32 - margin * 2.0).max(1.0);
        let scale = (available_w / width).min(available_h / height);
        let center_x = (min[0] + max[0]) * 0.5;
        let center_y = (min[1] + max[1]) * 0.5;
        Self {
            scale,
            rotation: 0.0,
            offset: [
                canvas[0] as f32 * 0.5 - center_x * scale,
                canvas[1] as f32 * 0.5 - center_y * scale,
            ],
        }
    }

    /// Apply to a model-space point.
    pub fn apply(self, point: [f32; 2]) -> [f32; 2] {
        let (sin, cos) = self.rotation.sin_cos();
        let x = point[0] * self.scale;
        let y = point[1] * self.scale;
        [
            x * cos - y * sin + self.offset[0],
            x * sin + y * cos + self.offset[1],
        ]
    }
}
