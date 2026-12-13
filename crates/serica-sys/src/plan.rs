// SPDX-License-Identifier: GPL-3.0-or-later
//! Native `GpuFramePlan` snapshot for an external renderer.
//!
//! The plan pins its model and atlases, so it can outlive later player calls.
//! It is still thread-affine with the player that produced it.

use std::marker::PhantomData;
use std::os::raw::{c_char, c_int};

use crate::{last_error, Error};

#[repr(C)]
pub struct SericaPlanHandle {
    _private: [u8; 0],
}

use crate::player::SericaPlayerHandle;

extern "C" {
    fn serica_player_prepare_plan(
        player: *const SericaPlayerHandle,
        width: u32,
        height: u32,
        error: *mut c_char,
        error_size: usize,
    ) -> *mut SericaPlanHandle;
    fn serica_plan_free(plan: *mut SericaPlanHandle);
    fn serica_plan_width(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_height(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_mask_count(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_clear_color(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_smoothing(plan: *const SericaPlanHandle) -> c_int;

    fn serica_plan_atlas_count(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_atlas_width(plan: *const SericaPlanHandle, index: u32) -> u32;
    fn serica_plan_atlas_height(plan: *const SericaPlanHandle, index: u32) -> u32;
    fn serica_plan_atlas_identity(plan: *const SericaPlanHandle, index: u32) -> u64;
    fn serica_plan_atlas_copy_rgba(
        plan: *const SericaPlanHandle,
        index: u32,
        out: *mut u8,
        size: usize,
    ) -> usize;

    fn serica_plan_mesh_count(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_mesh_atlas(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_rect(plan: *const SericaPlanHandle, mesh: u32, component: u32) -> u32;
    fn serica_plan_mesh_grid(plan: *const SericaPlanHandle, mesh: u32, axis: u32) -> u32;
    fn serica_plan_mesh_blend_mode(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_gain(plan: *const SericaPlanHandle, mesh: u32, channel: u32) -> f32;
    fn serica_plan_mesh_grayscale(plan: *const SericaPlanHandle, mesh: u32) -> f32;
    fn serica_plan_mesh_opacity(plan: *const SericaPlanHandle, mesh: u32) -> f32;
    fn serica_plan_mesh_clip_count(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_clip_at(plan: *const SericaPlanHandle, mesh: u32, index: u32) -> u32;
    fn serica_plan_mesh_vertex_count(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_copy_vertices(
        plan: *const SericaPlanHandle,
        mesh: u32,
        out: *mut f64,
        count: usize,
    ) -> usize;
    fn serica_plan_mesh_color_count(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_copy_colors(
        plan: *const SericaPlanHandle,
        mesh: u32,
        out: *mut u8,
        size: usize,
    ) -> usize;
    fn serica_plan_mesh_spatial_count(plan: *const SericaPlanHandle, mesh: u32) -> u32;
    fn serica_plan_mesh_spatial_at(
        plan: *const SericaPlanHandle,
        mesh: u32,
        pass: u32,
        out: *mut f32,
        count: usize,
    ) -> c_int;

    fn serica_plan_op_count(plan: *const SericaPlanHandle) -> u32;
    fn serica_plan_op_kind(plan: *const SericaPlanHandle, op: u32) -> u32;
    fn serica_plan_op_mask(plan: *const SericaPlanHandle, op: u32) -> u32;
    fn serica_plan_op_mesh(plan: *const SericaPlanHandle, op: u32) -> u32;
}

/// One atlas referenced by a plan.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AtlasInfo {
    /// Stable identity while the plan's model is alive (native pointer value).
    pub identity: u64,
    pub width: u32,
    pub height: u32,
}

/// One mosaic/blur pass applied to a mesh.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct SpatialPass {
    pub left: u32,
    pub top: u32,
    pub right: u32,
    pub bottom: u32,
    pub mosaic_cell: f32,
    pub mosaic_phase: [f32; 2],
    pub mosaic_corner: Option<[bool; 2]>,
    pub blur_kernel: u32,
    pub vertical: bool,
}

/// Plane operation.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OpKind {
    ClearMask,
    DrawMask,
    EndMask,
    DrawColor,
}

impl OpKind {
    fn from_raw(raw: u32) -> Self {
        match raw {
            0 => Self::ClearMask,
            1 => Self::DrawMask,
            2 => Self::EndMask,
            _ => Self::DrawColor,
        }
    }
}

/// One ordered plane operation.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Op {
    pub kind: OpKind,
    pub mask: u32,
    pub mesh: u32,
}

/// One drawable mesh copied out of the native plan.
#[derive(Debug, Clone)]
pub struct Mesh {
    pub atlas: u32,
    pub left: u32,
    pub top: u32,
    pub width: u32,
    pub height: u32,
    pub grid: [u32; 2],
    pub blend_mode: u32,
    pub gain: [f32; 4],
    pub grayscale: f32,
    pub opacity: f32,
    pub clips: Vec<u32>,
    /// Row-major `(grid.x + 1) * (grid.y + 1)` vertices.
    pub vertices: Vec<[f64; 4]>,
    /// Optional RGBA8 per-vertex colors in mesh row order.
    pub colors: Vec<[u8; 4]>,
    pub spatial: Vec<SpatialPass>,
}

/// Native frame plan snapshot.
pub struct Plan {
    raw: *mut SericaPlanHandle,
    _not_send: PhantomData<*mut ()>,
}

impl std::fmt::Debug for Plan {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter
            .debug_struct("serica_sys::Plan")
            .field("width", &self.width())
            .field("height", &self.height())
            .field("meshes", &self.mesh_count())
            .field("ops", &self.op_count())
            .finish()
    }
}

impl Plan {
    pub(crate) fn prepare(
        player: *const SericaPlayerHandle,
        width: u32,
        height: u32,
    ) -> Result<Self, Error> {
        let mut error = [0 as c_char; 512];
        let raw = unsafe {
            serica_player_prepare_plan(player, width, height, error.as_mut_ptr(), error.len())
        };
        if raw.is_null() {
            return Err(last_error(&error));
        }
        Ok(Self {
            raw,
            _not_send: PhantomData,
        })
    }

    pub fn width(&self) -> u32 {
        unsafe { serica_plan_width(self.raw) }
    }

    pub fn height(&self) -> u32 {
        unsafe { serica_plan_height(self.raw) }
    }

    pub fn mask_count(&self) -> u32 {
        unsafe { serica_plan_mask_count(self.raw) }
    }

    /// Packed native clear color, `0xRRGGBBAA`.
    pub fn clear_color(&self) -> u32 {
        unsafe { serica_plan_clear_color(self.raw) }
    }

    /// Clear color as straight RGBA bytes.
    pub fn clear_rgba(&self) -> [u8; 4] {
        let packed = self.clear_color();
        [
            (packed >> 24) as u8,
            (packed >> 16) as u8,
            (packed >> 8) as u8,
            packed as u8,
        ]
    }

    pub fn smoothing(&self) -> bool {
        unsafe { serica_plan_smoothing(self.raw) != 0 }
    }

    pub fn atlas_count(&self) -> u32 {
        unsafe { serica_plan_atlas_count(self.raw) }
    }

    pub fn atlas(&self, index: u32) -> Option<AtlasInfo> {
        if index >= self.atlas_count() {
            return None;
        }
        Some(AtlasInfo {
            identity: unsafe { serica_plan_atlas_identity(self.raw, index) },
            width: unsafe { serica_plan_atlas_width(self.raw, index) },
            height: unsafe { serica_plan_atlas_height(self.raw, index) },
        })
    }

    /// Copy one atlas as straight RGBA8.
    pub fn atlas_rgba(&self, index: u32) -> Option<Vec<u8>> {
        let info = self.atlas(index)?;
        let required = info.width as usize * info.height as usize * 4;
        let mut bytes = vec![0u8; required];
        let written = unsafe {
            serica_plan_atlas_copy_rgba(self.raw, index, bytes.as_mut_ptr(), bytes.len())
        };
        (written == required).then_some(bytes)
    }

    pub fn mesh_count(&self) -> u32 {
        unsafe { serica_plan_mesh_count(self.raw) }
    }

    pub fn mesh(&self, index: u32) -> Option<Mesh> {
        if index >= self.mesh_count() {
            return None;
        }
        let vertex_count = unsafe { serica_plan_mesh_vertex_count(self.raw, index) } as usize;
        let mut raw_vertices = vec![0f64; vertex_count * 4];
        let copied = unsafe {
            serica_plan_mesh_copy_vertices(self.raw, index, raw_vertices.as_mut_ptr(), vertex_count)
        };
        if copied != vertex_count {
            return None;
        }
        let vertices = raw_vertices
            .chunks_exact(4)
            .map(|v| [v[0], v[1], v[2], v[3]])
            .collect();
        let color_count = unsafe { serica_plan_mesh_color_count(self.raw, index) } as usize;
        let mut colors = Vec::new();
        if color_count > 0 {
            let mut raw_colors = vec![0u8; color_count * 4];
            let written = unsafe {
                serica_plan_mesh_copy_colors(
                    self.raw,
                    index,
                    raw_colors.as_mut_ptr(),
                    raw_colors.len(),
                )
            };
            if written != raw_colors.len() {
                return None;
            }
            colors = raw_colors
                .chunks_exact(4)
                .map(|c| [c[0], c[1], c[2], c[3]])
                .collect();
        }
        let clip_count = unsafe { serica_plan_mesh_clip_count(self.raw, index) } as usize;
        let clips = (0..clip_count)
            .map(|clip| unsafe { serica_plan_mesh_clip_at(self.raw, index, clip as u32) })
            .collect();
        let spatial_count = unsafe { serica_plan_mesh_spatial_count(self.raw, index) } as usize;
        let mut spatial = Vec::with_capacity(spatial_count);
        for pass in 0..spatial_count {
            let mut values = [0f32; 16];
            let ok = unsafe {
                serica_plan_mesh_spatial_at(
                    self.raw,
                    index,
                    pass as u32,
                    values.as_mut_ptr(),
                    values.len(),
                )
            };
            if ok == 0 {
                continue;
            }
            let flags = values[7] as u32;
            spatial.push(SpatialPass {
                left: values[0] as u32,
                top: values[1] as u32,
                right: values[2] as u32,
                bottom: values[3] as u32,
                mosaic_cell: values[4],
                mosaic_phase: [values[5], values[6]],
                mosaic_corner: (flags & 1 != 0).then_some([flags & 2 != 0, flags & 4 != 0]),
                blur_kernel: values[8] as u32,
                vertical: values[9] != 0.0,
            });
        }
        let rect = |component| unsafe { serica_plan_mesh_rect(self.raw, index, component) };
        Some(Mesh {
            atlas: unsafe { serica_plan_mesh_atlas(self.raw, index) },
            left: rect(0),
            top: rect(1),
            width: rect(2),
            height: rect(3),
            grid: [
                unsafe { serica_plan_mesh_grid(self.raw, index, 0) },
                unsafe { serica_plan_mesh_grid(self.raw, index, 1) },
            ],
            blend_mode: unsafe { serica_plan_mesh_blend_mode(self.raw, index) },
            gain: [
                unsafe { serica_plan_mesh_gain(self.raw, index, 0) },
                unsafe { serica_plan_mesh_gain(self.raw, index, 1) },
                unsafe { serica_plan_mesh_gain(self.raw, index, 2) },
                unsafe { serica_plan_mesh_gain(self.raw, index, 3) },
            ],
            grayscale: unsafe { serica_plan_mesh_grayscale(self.raw, index) },
            opacity: unsafe { serica_plan_mesh_opacity(self.raw, index) },
            clips,
            vertices,
            colors,
            spatial,
        })
    }

    pub fn op_count(&self) -> u32 {
        unsafe { serica_plan_op_count(self.raw) }
    }

    pub fn op(&self, index: u32) -> Option<Op> {
        if index >= self.op_count() {
            return None;
        }
        Some(Op {
            kind: OpKind::from_raw(unsafe { serica_plan_op_kind(self.raw, index) }),
            mask: unsafe { serica_plan_op_mask(self.raw, index) },
            mesh: unsafe { serica_plan_op_mesh(self.raw, index) },
        })
    }
}

impl Drop for Plan {
    fn drop(&mut self) {
        unsafe { serica_plan_free(self.raw) };
    }
}
