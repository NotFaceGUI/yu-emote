//! Shared wgpu frame types and the headless device helper.
//!
//! The Serica player executes its native frame plan in the crate's wgpu
//! renderer and returns a [`GpuFrame`] over an `Rgba8Unorm` texture. A CPU composite plus upload remains the fallback for plans the
//! native executor does not cover.

use crate::error::EmoteError;

/// Target format used by the kernel and this crate.
pub const TARGET_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

/// GPU frame statistics.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, serde::Serialize)]
pub struct GpuStats {
    /// Whether the native plan renderer produced this frame.
    pub native: bool,
    /// Color draws issued.
    pub draw_calls: u64,
    /// Triangles represented by those draws.
    pub triangles: u64,
    /// Vertices uploaded.
    pub vertices: u64,
    /// Mask passes.
    pub mask_passes: u64,
    /// Items with feedback history.
    pub skipped_feedback: u64,
    /// Items whose texture resource was not uploaded.
    pub missing_textures: u64,
    /// Items with more than one inner mask owner.
    pub multi_mask_items: u64,
}

/// A rendered frame. The view stays valid until the next render call.
pub struct GpuFrame {
    /// Texture view over the renderer's color target.
    pub view: wgpu::TextureView,
    /// Frame width.
    pub width: u32,
    /// Frame height.
    pub height: u32,
    /// Draw statistics.
    pub stats: GpuStats,
}

/// Create a standalone wgpu context for headless CLI/tests.
#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn headless_context()
-> Result<(wgpu::Instance, wgpu::Device, wgpu::Queue, wgpu::AdapterInfo), EmoteError> {
    let instance = wgpu::Instance::new(wgpu::InstanceDescriptor {
        backends: wgpu::Backends::PRIMARY,
        ..wgpu::InstanceDescriptor::new_without_display_handle()
    });
    let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::HighPerformance,
        force_fallback_adapter: false,
        compatible_surface: None,
        apply_limit_buckets: false,
    }))
    .map_err(|error| EmoteError::Gpu(format!("request_adapter: {error}")))?;
    let info = adapter.get_info();
    let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
        label: Some("yu-emote device"),
        required_features: wgpu::Features::empty(),
        required_limits: wgpu::Limits::default(),
        experimental_features: wgpu::ExperimentalFeatures::disabled(),
        memory_hints: wgpu::MemoryHints::Performance,
        trace: wgpu::Trace::Off,
    }))
    .map_err(|error| EmoteError::Gpu(format!("request_device: {error}")))?;
    Ok((instance, device, queue, info))
}
