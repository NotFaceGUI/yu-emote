//! Native `wgpu` executor for Serica `GpuFramePlan`s.
//!
//! This first implementation covers the ordinary character profile: normal
//! alpha compositing, alpha-coverage masks, per-vertex tint, gain, grayscale
//! and opacity. Plans that use a non-normal blend mode or a mosaic/blur pass
//! are reported as unsupported so the caller can fall back to the CPU oracle.

use std::collections::HashMap;

use serica_sys::{Mesh, OpKind, Plan};
use wgpu::util::DeviceExt;

use crate::gpu::TARGET_FORMAT;

/// Why a plan could not be executed natively.
#[derive(Debug)]
pub enum NativeError {
    /// The plan uses a feature this renderer does not implement yet.
    Unsupported(String),
    /// A GPU resource or shader operation failed.
    Gpu(String),
}

impl std::fmt::Display for NativeError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Unsupported(message) | Self::Gpu(message) => formatter.write_str(message),
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct MeshParams {
    screen: [f32; 2],
    atlas_size: [f32; 2],
    rect: [f32; 4],
    gain: [f32; 4],
    gray_opacity: [f32; 2],
    flags: [f32; 2],
}

const MAX_CLIPS: usize = 8;

const SHADER: &str = r#"
struct Params {
    screen: vec2<f32>,
    atlas_size: vec2<f32>,
    rect: vec4<f32>,
    gain: vec4<f32>,
    gray_opacity: vec2<f32>,
    flags: vec2<f32>,
};

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var atlas_tex: texture_2d<f32>;
@group(0) @binding(2) var atlas_sampler: sampler;
@group(0) @binding(3) var mask0: texture_2d<f32>;
@group(0) @binding(4) var mask1: texture_2d<f32>;
@group(0) @binding(5) var mask2: texture_2d<f32>;
@group(0) @binding(6) var mask3: texture_2d<f32>;
@group(0) @binding(7) var mask4: texture_2d<f32>;
@group(0) @binding(8) var mask5: texture_2d<f32>;
@group(0) @binding(9) var mask6: texture_2d<f32>;
@group(0) @binding(10) var mask7: texture_2d<f32>;

struct VertexIn {
    @location(0) position: vec2<f32>,
    @location(1) uv: vec2<f32>,
    @location(2) color: vec4<f32>,
};

struct VertexOut {
    @builtin(position) clip_position: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) color: vec4<f32>,
    @location(2) screen: vec2<f32>,
};

@vertex
fn vs_main(vertex: VertexIn) -> VertexOut {
    var out: VertexOut;
    out.clip_position = vec4<f32>(
        vertex.position.x / params.screen.x * 2.0 - 1.0,
        1.0 - vertex.position.y / params.screen.y * 2.0,
        0.0,
        1.0,
    );
    let size = vec2<f32>(textureDimensions(atlas_tex));
    let texel = params.rect.xy + clamp(vertex.uv, vec2<f32>(0.0), vec2<f32>(1.0)) * params.rect.zw;
    let clamped = clamp(texel, params.rect.xy + vec2<f32>(0.5), params.rect.xy + params.rect.zw - vec2<f32>(0.5));
    out.uv = clamped / size;
    out.color = vertex.color;
    out.screen = vertex.position;
    return out;
}

fn clip_coverage(position: vec2<f32>) -> f32 {
    let limits = vec2<i32>(textureDimensions(mask0));
    let pixel = clamp(vec2<i32>(floor(position)), vec2<i32>(0), limits - vec2<i32>(1));
    var coverage = 1.0;
    let count = u32(params.flags.x + 0.5);
    if (count >= 1u) { coverage = coverage * textureLoad(mask0, pixel, 0).x; }
    if (count >= 2u) { coverage = coverage * textureLoad(mask1, pixel, 0).x; }
    if (count >= 3u) { coverage = coverage * textureLoad(mask2, pixel, 0).x; }
    if (count >= 4u) { coverage = coverage * textureLoad(mask3, pixel, 0).x; }
    if (count >= 5u) { coverage = coverage * textureLoad(mask4, pixel, 0).x; }
    if (count >= 6u) { coverage = coverage * textureLoad(mask5, pixel, 0).x; }
    if (count >= 7u) { coverage = coverage * textureLoad(mask6, pixel, 0).x; }
    if (count >= 8u) { coverage = coverage * textureLoad(mask7, pixel, 0).x; }
    return coverage;
}

@fragment
fn fs_color(vertex: VertexOut) -> @location(0) vec4<f32> {
    let texel = textureSample(atlas_tex, atlas_sampler, vertex.uv);
    let tint = select(vec4<f32>(1.0), vertex.color, params.flags.y > 0.5);
    let gain = params.gain * tint;
    let gray = dot(texel.rgb, vec3<f32>(0.298912, 0.586611, 0.114478));
    let color = mix(texel.rgb, vec3<f32>(gray), params.gray_opacity.x) * gain.rgb;
    var alpha = texel.a * gain.a * params.gray_opacity.y;
    alpha = clamp(alpha * clip_coverage(vertex.screen), 0.0, 1.0);
    return vec4<f32>(color * alpha, alpha);
}

@fragment
fn fs_mask(vertex: VertexOut) -> @location(0) vec4<f32> {
    let texel = textureSample(atlas_tex, atlas_sampler, vertex.uv);
    let tint = select(vec4<f32>(1.0), vertex.color, params.flags.y > 0.5);
    let gain = params.gain * tint;
    var alpha = texel.a * gain.a * params.gray_opacity.y;
    alpha = clamp(alpha * clip_coverage(vertex.screen), 0.0, 1.0);
    return vec4<f32>(alpha, 0.0, 0.0, 0.0);
}

struct FinalOut {
    @builtin(position) clip_position: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_final(@builtin(vertex_index) index: u32) -> FinalOut {
    var out: FinalOut;
    let positions = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0),
        vec2<f32>(3.0, -1.0),
        vec2<f32>(-1.0, 3.0),
    );
    let position = positions[index];
    out.clip_position = vec4<f32>(position, 0.0, 1.0);
    out.uv = vec2<f32>((position.x + 1.0) * 0.5, 1.0 - (position.y + 1.0) * 0.5);
    return out;
}

@group(0) @binding(0) var premultiplied: texture_2d<f32>;
@group(0) @binding(1) var premultiplied_sampler: sampler;

@fragment
fn fs_final(vertex: FinalOut) -> @location(0) vec4<f32> {
    let texel = textureSample(premultiplied, premultiplied_sampler, vertex.uv);
    if (texel.a <= 0.0001) {
        return vec4<f32>(texel.rgb, texel.a);
    }
    return vec4<f32>(texel.rgb / texel.a, texel.a);
}
"#;

#[derive(Clone)]
struct AtlasTexture {
    identity: u64,
    width: u32,
    height: u32,
    view: wgpu::TextureView,
}

#[derive(Clone)]
struct MaskTexture {
    _texture: wgpu::Texture,
    view: wgpu::TextureView,
}

struct CachedDraw {
    atlas: u64,
    clips: Vec<u32>,
    vertex: wgpu::Buffer,
    vertex_capacity: u64,
    uniform: wgpu::Buffer,
    bind_group: wgpu::BindGroup,
}

struct Draw {
    vertex: wgpu::Buffer,
    index: wgpu::Buffer,
    index_count: u32,
    bind_group: wgpu::BindGroup,
}

/// Native frame-plan renderer.
pub struct NativeRenderer {
    device: wgpu::Device,
    queue: wgpu::Queue,
    mesh_layout: wgpu::BindGroupLayout,
    final_layout: wgpu::BindGroupLayout,
    color_pipeline: wgpu::RenderPipeline,
    mask_pipeline: wgpu::RenderPipeline,
    final_pipeline: wgpu::RenderPipeline,
    final_pipeline_flip: wgpu::RenderPipeline,
    flip_x: bool,
    linear_sampler: wgpu::Sampler,
    nearest_sampler: wgpu::Sampler,
    white_mask: MaskTexture,
    atlases: HashMap<u64, AtlasTexture>,
    by_index: HashMap<u32, AtlasTexture>,
    draws: HashMap<u32, CachedDraw>,
    masks: Vec<Option<MaskTexture>>,
    mask_size: [u32; 2],
    index_cache: HashMap<(u32, u32), wgpu::Buffer>,
    premultiplied: Option<wgpu::Texture>,
    premultiplied_view: Option<wgpu::TextureView>,
    premultiplied_size: [u32; 2],
}

impl NativeRenderer {
    pub fn new(device: wgpu::Device, queue: wgpu::Queue) -> Self {
        let mesh_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("yu-emote native mesh layout"),
            entries: &{
                let mut entries = Vec::with_capacity(3 + MAX_CLIPS);
                entries.push(wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(
                            std::mem::size_of::<MeshParams>() as u64
                        ),
                    },
                    count: None,
                });
                entries.push(wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                });
                entries.push(wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                });
                for binding in 0..MAX_CLIPS {
                    entries.push(wgpu::BindGroupLayoutEntry {
                        binding: 3 + binding as u32,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: true },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    });
                }
                entries
            },
        });
        let final_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("yu-emote native final layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
            ],
        });
        let mesh_pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("yu-emote native mesh pipeline layout"),
            bind_group_layouts: &[Some(&mesh_layout)],
            immediate_size: 0,
        });
        let final_pipeline_layout =
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("yu-emote native final pipeline layout"),
                bind_group_layouts: &[Some(&final_layout)],
                immediate_size: 0,
            });
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("yu-emote native shader"),
            source: wgpu::ShaderSource::Wgsl(SHADER.into()),
        });
        let flip_source = SHADER.replace(
            "out.uv = vec2<f32>((position.x + 1.0) * 0.5, 1.0 - (position.y + 1.0) * 0.5);",
            "out.uv = vec2<f32>(1.0 - (position.x + 1.0) * 0.5, 1.0 - (position.y + 1.0) * 0.5);",
        );
        debug_assert_ne!(
            flip_source, SHADER,
            "native flip shader replacement pattern drifted"
        );
        let shader_flip = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("yu-emote native flip shader"),
            source: wgpu::ShaderSource::Wgsl(flip_source.into()),
        });
        let color_pipeline = color_pipeline(&device, &mesh_pipeline_layout, &shader);
        let mask_pipeline = mask_pipeline(&device, &mesh_pipeline_layout, &shader);
        let final_pipeline_flip = final_pipeline(&device, &final_pipeline_layout, &shader_flip);
        let final_pipeline = final_pipeline(&device, &final_pipeline_layout, &shader);
        let sampler = |filter: wgpu::FilterMode| {
            device.create_sampler(&wgpu::SamplerDescriptor {
                label: Some("yu-emote native sampler"),
                address_mode_u: wgpu::AddressMode::ClampToEdge,
                address_mode_v: wgpu::AddressMode::ClampToEdge,
                address_mode_w: wgpu::AddressMode::ClampToEdge,
                mag_filter: filter,
                min_filter: filter,
                mipmap_filter: wgpu::MipmapFilterMode::Nearest,
                ..wgpu::SamplerDescriptor::default()
            })
        };
        let linear_sampler = sampler(wgpu::FilterMode::Linear);
        let nearest_sampler = sampler(wgpu::FilterMode::Nearest);
        let white_mask = create_dummy_mask(&device, &queue);
        Self {
            device,
            queue,
            mesh_layout,
            final_layout,
            color_pipeline,
            mask_pipeline,
            final_pipeline,
            final_pipeline_flip,
            flip_x: false,
            linear_sampler,
            nearest_sampler,
            white_mask,
            atlases: HashMap::new(),
            by_index: HashMap::new(),
            draws: HashMap::new(),
            masks: Vec::new(),
            mask_size: [0, 0],
            index_cache: HashMap::new(),
            premultiplied: None,
            premultiplied_view: None,
            premultiplied_size: [0, 0],
        }
    }

    /// Mirror the final unpremultiplied output horizontally.
    pub fn set_flip_x(&mut self, flip_x: bool) {
        self.flip_x = flip_x;
    }

    fn ensure_atlas(&mut self, plan: &Plan, index: u32) -> Result<(), NativeError> {
        let info = plan
            .atlas(index)
            .ok_or_else(|| NativeError::Gpu(format!("plan atlas {index} missing")))?;
        if let Some(atlas) = self.atlases.get(&info.identity) {
            if atlas.width == info.width && atlas.height == info.height {
                self.by_index.insert(index, atlas.clone());
                return Ok(());
            }
        }
        let pixels = plan
            .atlas_rgba(index)
            .ok_or_else(|| NativeError::Gpu(format!("plan atlas {index} bytes missing")))?;
        let texture = self.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("yu-emote atlas"),
            size: wgpu::Extent3d {
                width: info.width,
                height: info.height,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        self.queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture: &texture,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            &pixels,
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(info.width * 4),
                rows_per_image: Some(info.height),
            },
            wgpu::Extent3d {
                width: info.width,
                height: info.height,
                depth_or_array_layers: 1,
            },
        );
        let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
        let atlas = AtlasTexture {
            identity: info.identity,
            width: info.width,
            height: info.height,
            view,
        };
        self.atlases.insert(info.identity, atlas.clone());
        self.by_index.insert(index, atlas);
        Ok(())
    }

    fn ensure_targets(&mut self, width: u32, height: u32) {
        if self.premultiplied_size == [width, height] && self.premultiplied.is_some() {
            return;
        }
        let texture = self.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("yu-emote premultiplied frame"),
            size: wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: TARGET_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
        self.premultiplied = Some(texture);
        self.premultiplied_view = Some(view);
        self.premultiplied_size = [width, height];
    }

    fn index_buffer(&mut self, grid: [u32; 2]) -> wgpu::Buffer {
        if let Some(buffer) = self.index_cache.get(&(grid[0], grid[1])) {
            return buffer.clone();
        }
        let (gx, gy) = (grid[0], grid[1]);
        let mut indices = Vec::with_capacity((gx * gy * 6) as usize);
        for y in 0..gy {
            for x in 0..gx {
                let i00 = y * (gx + 1) + x;
                let i10 = i00 + 1;
                let i01 = i00 + gx + 1;
                let i11 = i01 + 1;
                indices.extend_from_slice(&[i00, i10, i11, i00, i11, i01]);
            }
        }
        let mut bytes = Vec::with_capacity(indices.len() * 4);
        for index in indices {
            bytes.extend_from_slice(&index.to_le_bytes());
        }
        let buffer = self
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("yu-emote native index buffer"),
                contents: &bytes,
                usage: wgpu::BufferUsages::INDEX,
            });
        self.index_cache.insert((grid[0], grid[1]), buffer.clone());
        buffer
    }

    fn draw_for(
        &mut self,
        mesh_index: u32,
        mesh: &Mesh,
        screen: [u32; 2],
        samples: bool,
        clip_views: &[wgpu::TextureView],
    ) -> Result<Draw, NativeError> {
        if mesh.clips.len() > MAX_CLIPS {
            return Err(NativeError::Unsupported(format!(
                "mesh uses {} clip masks (max {MAX_CLIPS})",
                mesh.clips.len()
            )));
        }
        let expected = (mesh.grid[0] as usize + 1) * (mesh.grid[1] as usize + 1);
        if mesh.vertices.len() != expected {
            return Err(NativeError::Gpu(format!(
                "mesh has {} vertices, grid needs {expected}",
                mesh.vertices.len()
            )));
        }
        let atlas = self
            .by_index
            .get(&mesh.atlas)
            .cloned()
            .ok_or_else(|| NativeError::Gpu(format!("atlas {} not uploaded", mesh.atlas)))?;
        let mut vertex_bytes = Vec::with_capacity(mesh.vertices.len() * 32);
        for (index, vertex) in mesh.vertices.iter().enumerate() {
            let color = mesh
                .colors
                .get(index)
                .map(|color| {
                    [
                        color[0] as f32 / 255.0,
                        color[1] as f32 / 255.0,
                        color[2] as f32 / 255.0,
                        color[3] as f32 / 255.0,
                    ]
                })
                .unwrap_or([1.0, 1.0, 1.0, 1.0]);
            for value in [
                vertex[0] as f32,
                vertex[1] as f32,
                vertex[2] as f32,
                vertex[3] as f32,
                color[0],
                color[1],
                color[2],
                color[3],
            ] {
                vertex_bytes.extend_from_slice(&value.to_le_bytes());
            }
        }
        let params = MeshParams {
            screen: [screen[0] as f32, screen[1] as f32],
            atlas_size: [atlas.width as f32, atlas.height as f32],
            rect: [
                mesh.left as f32,
                mesh.top as f32,
                mesh.width as f32,
                mesh.height as f32,
            ],
            gain: mesh.gain,
            gray_opacity: [mesh.grayscale, mesh.opacity],
            flags: [
                mesh.clips.len() as f32,
                if mesh.colors.is_empty() { 0.0 } else { 1.0 },
            ],
        };
        let mut uniform_bytes = Vec::with_capacity(64);
        for value in [
            params.screen[0],
            params.screen[1],
            params.atlas_size[0],
            params.atlas_size[1],
            params.rect[0],
            params.rect[1],
            params.rect[2],
            params.rect[3],
            params.gain[0],
            params.gain[1],
            params.gain[2],
            params.gain[3],
            params.gray_opacity[0],
            params.gray_opacity[1],
            params.flags[0],
            params.flags[1],
        ] {
            uniform_bytes.extend_from_slice(&value.to_le_bytes());
        }
        let index_buffer = self.index_buffer(mesh.grid);
        let needed = vertex_bytes.len() as u64;
        let reuse = self
            .draws
            .get(&mesh_index)
            .is_some_and(|draw| draw.atlas == atlas.identity && draw.clips == mesh.clips);
        if !reuse {
            let vertex = self.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("yu-emote native vertex buffer"),
                size: needed.max(256),
                usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let uniform = self.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("yu-emote native mesh uniform"),
                size: 64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let sampler = if samples {
                &self.linear_sampler
            } else {
                &self.nearest_sampler
            };
            let mut entries = Vec::with_capacity(3 + MAX_CLIPS);
            entries.push(wgpu::BindGroupEntry {
                binding: 0,
                resource: uniform.as_entire_binding(),
            });
            entries.push(wgpu::BindGroupEntry {
                binding: 1,
                resource: wgpu::BindingResource::TextureView(&atlas.view),
            });
            entries.push(wgpu::BindGroupEntry {
                binding: 2,
                resource: wgpu::BindingResource::Sampler(sampler),
            });
            for slot in 0..MAX_CLIPS {
                let view = clip_views.get(slot).unwrap_or(&self.white_mask.view);
                entries.push(wgpu::BindGroupEntry {
                    binding: 3 + slot as u32,
                    resource: wgpu::BindingResource::TextureView(view),
                });
            }
            let bind_group = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("yu-emote native mesh bind"),
                layout: &self.mesh_layout,
                entries: &entries,
            });
            self.draws.insert(
                mesh_index,
                CachedDraw {
                    atlas: atlas.identity,
                    clips: mesh.clips.clone(),
                    vertex,
                    vertex_capacity: needed.max(256),
                    uniform,
                    bind_group,
                },
            );
        } else if self
            .draws
            .get(&mesh_index)
            .is_some_and(|draw| draw.vertex_capacity < needed)
        {
            let vertex = self.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("yu-emote native vertex buffer"),
                size: needed.next_multiple_of(256),
                usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            if let Some(draw) = self.draws.get_mut(&mesh_index) {
                draw.vertex = vertex;
                draw.vertex_capacity = needed.next_multiple_of(256);
            }
        }
        let draw = self
            .draws
            .get(&mesh_index)
            .ok_or_else(|| NativeError::Gpu("cached draw disappeared".to_owned()))?;
        self.queue.write_buffer(&draw.vertex, 0, &vertex_bytes);
        self.queue.write_buffer(&draw.uniform, 0, &uniform_bytes);
        Ok(Draw {
            vertex: draw.vertex.clone(),
            index: index_buffer,
            index_count: mesh.grid[0] * mesh.grid[1] * 6,
            bind_group: draw.bind_group.clone(),
        })
    }

    fn ensure_masks(&mut self, count: u32, width: u32, height: u32) {
        if self.mask_size != [width, height] {
            self.masks.clear();
            self.mask_size = [width, height];
        }
        if self.masks.len() < count as usize {
            self.masks.resize(count as usize, None);
        }
    }

    fn ensure_mask(
        &mut self,
        mask: u32,
        width: u32,
        height: u32,
    ) -> Result<wgpu::TextureView, NativeError> {
        if mask as usize >= self.masks.len() {
            self.masks.resize(mask as usize + 1, None);
        }
        if self.masks[mask as usize].is_none() {
            let texture = self.device.create_texture(&wgpu::TextureDescriptor {
                label: Some("yu-emote native mask"),
                size: wgpu::Extent3d {
                    width,
                    height,
                    depth_or_array_layers: 1,
                },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::R8Unorm,
                usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                    | wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            });
            let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
            self.masks[mask as usize] = Some(MaskTexture {
                _texture: texture,
                view,
            });
        }
        self.masks[mask as usize]
            .as_ref()
            .map(|mask| mask.view.clone())
            .ok_or_else(|| NativeError::Gpu(format!("mask {mask} missing")))
    }

    fn clip_views(&self, clips: &[u32]) -> Result<Vec<wgpu::TextureView>, NativeError> {
        clips
            .iter()
            .map(|clip| {
                self.masks
                    .get(*clip as usize)
                    .and_then(Option::as_ref)
                    .map(|mask| mask.view.clone())
                    .ok_or_else(|| NativeError::Gpu(format!("clip mask {clip} missing")))
            })
            .collect()
    }

    /// Render one plan into `target`.
    pub fn render(
        &mut self,
        plan: &Plan,
        target: &wgpu::Texture,
    ) -> Result<crate::gpu::GpuStats, NativeError> {
        self.render_with_clear(plan, target, None)
    }

    /// Render one plan into `target`, optionally replacing the plan clear color.
    pub fn render_with_clear(
        &mut self,
        plan: &Plan,
        target: &wgpu::Texture,
        clear_override: Option<[u8; 4]>,
    ) -> Result<crate::gpu::GpuStats, NativeError> {
        let trace = std::env::var_os("YURIS_GPU_TRACE").is_some();
        let started = std::time::Instant::now();
        let width = plan.width();
        let height = plan.height();
        if width == 0 || height == 0 {
            return Err(NativeError::Gpu("zero-sized plan".to_owned()));
        }
        if target.width() != width || target.height() != height {
            return Err(NativeError::Gpu(format!(
                "target {}x{} does not match plan {width}x{height}",
                target.width(),
                target.height()
            )));
        }
        if target.format() != crate::gpu::TARGET_FORMAT {
            return Err(NativeError::Gpu(format!(
                "target format {:?} does not match {:?}",
                target.format(),
                crate::gpu::TARGET_FORMAT
            )));
        }
        // Copy each mesh once per frame, then validate before touching GPU state.
        let meshes: Vec<Option<Mesh>> = (0..plan.mesh_count())
            .map(|index| plan.mesh(index))
            .collect();
        for (index, mesh) in meshes.iter().enumerate() {
            let Some(mesh) = mesh else {
                return Err(NativeError::Gpu(format!("mesh {index} missing")));
            };
            if mesh.blend_mode != 0 {
                return Err(NativeError::Unsupported(format!(
                    "blend mode {}",
                    mesh.blend_mode
                )));
            }
            if !mesh.spatial.is_empty() {
                return Err(NativeError::Unsupported("spatial pass".to_owned()));
            }
            if mesh.clips.len() > MAX_CLIPS {
                return Err(NativeError::Unsupported("too many clips".to_owned()));
            }
        }
        self.by_index.clear();
        for index in 0..plan.atlas_count() {
            self.ensure_atlas(plan, index)?;
        }
        self.ensure_targets(width, height);
        let mut stats = crate::gpu::GpuStats {
            native: true,
            ..crate::gpu::GpuStats::default()
        };
        self.ensure_masks(plan.mask_count(), width, height);
        let mut color_ops = Vec::new();
        // Cached mask textures persist between frames. Clear every slot up
        // front so a newly referenced mask can never inherit stale coverage.
        {
            let mut clears = self
                .device
                .create_command_encoder(&wgpu::CommandEncoderDescriptor {
                    label: Some("yu-emote native mask reset"),
                });
            for mask in self.masks.iter().flatten() {
                let _pass = clears.begin_render_pass(&wgpu::RenderPassDescriptor {
                    label: Some("yu-emote native mask reset"),
                    color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                        view: &mask.view,
                        depth_slice: None,
                        resolve_target: None,
                        ops: wgpu::Operations {
                            load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                            store: wgpu::StoreOp::Store,
                        },
                    })],
                    depth_stencil_attachment: None,
                    timestamp_writes: None,
                    occlusion_query_set: None,
                    multiview_mask: None,
                });
            }
            self.queue.submit(Some(clears.finish()));
        }
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor {
                label: Some("yu-emote native frame"),
            });
        let mut mask_count = 0u64;
        for op_index in 0..plan.op_count() {
            let Some(op) = plan.op(op_index) else {
                continue;
            };
            match op.kind {
                OpKind::ClearMask => {
                    let mask_view = self.ensure_mask(op.mask, width, height)?;
                    let _pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                        label: Some("yu-emote native mask clear"),
                        color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                            view: &mask_view,
                            depth_slice: None,
                            resolve_target: None,
                            ops: wgpu::Operations {
                                load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                                store: wgpu::StoreOp::Store,
                            },
                        })],
                        depth_stencil_attachment: None,
                        timestamp_writes: None,
                        occlusion_query_set: None,
                        multiview_mask: None,
                    });
                }
                OpKind::DrawMask => {
                    let Some(mesh) = meshes.get(op.mesh as usize).and_then(Option::as_ref) else {
                        continue;
                    };
                    let mask_view = self
                        .masks
                        .get(op.mask as usize)
                        .and_then(Option::as_ref)
                        .map(|mask| mask.view.clone())
                        .ok_or_else(|| NativeError::Gpu(format!("mask {} missing", op.mask)))?;
                    let clips = self.clip_views(&mesh.clips)?;
                    let draw =
                        self.draw_for(op.mesh, mesh, [width, height], plan.smoothing(), &clips)?;
                    let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                        label: Some("yu-emote native mask draw"),
                        color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                            view: &mask_view,
                            depth_slice: None,
                            resolve_target: None,
                            ops: wgpu::Operations {
                                load: wgpu::LoadOp::Load,
                                store: wgpu::StoreOp::Store,
                            },
                        })],
                        depth_stencil_attachment: None,
                        timestamp_writes: None,
                        occlusion_query_set: None,
                        multiview_mask: None,
                    });
                    pass.set_pipeline(&self.mask_pipeline);
                    pass.set_bind_group(0, &draw.bind_group, &[]);
                    pass.set_vertex_buffer(0, draw.vertex.slice(..));
                    pass.set_index_buffer(draw.index.slice(..), wgpu::IndexFormat::Uint32);
                    pass.draw_indexed(0..draw.index_count, 0, 0..1);
                    mask_count += 1;
                    stats.vertices += mesh.vertices.len() as u64;
                    stats.triangles += u64::from(draw.index_count / 3);
                }
                OpKind::EndMask => {}
                OpKind::DrawColor => color_ops.push(op.mesh),
            }
        }
        let clear = clear_override.unwrap_or_else(|| plan.clear_rgba());
        let alpha = clear[3] as f32 / 255.0;
        let clear_color = wgpu::Color {
            r: (clear[0] as f32 / 255.0 * alpha) as f64,
            g: (clear[1] as f32 / 255.0 * alpha) as f64,
            b: (clear[2] as f32 / 255.0 * alpha) as f64,
            a: alpha as f64,
        };
        {
            let premultiplied_view = self
                .premultiplied_view
                .as_ref()
                .cloned()
                .ok_or_else(|| NativeError::Gpu("no premultiplied target".to_owned()))?;
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("yu-emote native color pass"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &premultiplied_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(clear_color),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.color_pipeline);
            for mesh_index in color_ops {
                let Some(mesh) = meshes.get(mesh_index as usize).and_then(Option::as_ref) else {
                    continue;
                };
                let clips = self.clip_views(&mesh.clips)?;
                let draw =
                    self.draw_for(mesh_index, mesh, [width, height], plan.smoothing(), &clips)?;
                pass.set_bind_group(0, &draw.bind_group, &[]);
                pass.set_vertex_buffer(0, draw.vertex.slice(..));
                pass.set_index_buffer(draw.index.slice(..), wgpu::IndexFormat::Uint32);
                pass.draw_indexed(0..draw.index_count, 0, 0..1);
                stats.draw_calls += 1;
                stats.vertices += mesh.vertices.len() as u64;
                stats.triangles += u64::from(draw.index_count / 3);
            }
        }
        stats.mask_passes = mask_count;
        // Final unpremultiply into the caller's straight-RGBA target.
        let premultiplied_view = self
            .premultiplied_view
            .as_ref()
            .ok_or_else(|| NativeError::Gpu("no premultiplied target".to_owned()))?;
        let final_view = target.create_view(&wgpu::TextureViewDescriptor::default());
        let final_bind = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("yu-emote native final bind"),
            layout: &self.final_layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(premultiplied_view),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: wgpu::BindingResource::Sampler(&self.linear_sampler),
                },
            ],
        });
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("yu-emote native final pass"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &final_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(if self.flip_x {
                &self.final_pipeline_flip
            } else {
                &self.final_pipeline
            });
            pass.set_bind_group(0, &final_bind, &[]);
            pass.draw(0..3, 0..1);
        }
        self.queue.submit(Some(encoder.finish()));
        if trace {
            eprintln!("native render: {:?}", started.elapsed());
        }
        Ok(stats)
    }
}

fn color_pipeline(
    device: &wgpu::Device,
    layout: &wgpu::PipelineLayout,
    shader: &wgpu::ShaderModule,
) -> wgpu::RenderPipeline {
    let source_over = wgpu::BlendComponent {
        src_factor: wgpu::BlendFactor::One,
        dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
        operation: wgpu::BlendOperation::Add,
    };
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("yu-emote native color pipeline"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module: shader,
            entry_point: Some("vs_main"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            buffers: &[Some(vertex_layout())],
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            strip_index_format: None,
            front_face: wgpu::FrontFace::Ccw,
            cull_mode: None,
            unclipped_depth: false,
            polygon_mode: wgpu::PolygonMode::Fill,
            conservative: false,
        },
        depth_stencil: None,
        multisample: wgpu::MultisampleState::default(),
        fragment: Some(wgpu::FragmentState {
            module: shader,
            entry_point: Some("fs_color"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            targets: &[Some(wgpu::ColorTargetState {
                format: TARGET_FORMAT,
                blend: Some(wgpu::BlendState {
                    color: source_over,
                    alpha: source_over,
                }),
                write_mask: wgpu::ColorWrites::ALL,
            })],
        }),
        multiview_mask: None,
        cache: None,
    })
}

fn mask_pipeline(
    device: &wgpu::Device,
    layout: &wgpu::PipelineLayout,
    shader: &wgpu::ShaderModule,
) -> wgpu::RenderPipeline {
    let source_over = wgpu::BlendComponent {
        src_factor: wgpu::BlendFactor::One,
        dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
        operation: wgpu::BlendOperation::Add,
    };
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("yu-emote native mask pipeline"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module: shader,
            entry_point: Some("vs_main"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            buffers: &[Some(vertex_layout())],
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            strip_index_format: None,
            front_face: wgpu::FrontFace::Ccw,
            cull_mode: None,
            unclipped_depth: false,
            polygon_mode: wgpu::PolygonMode::Fill,
            conservative: false,
        },
        depth_stencil: None,
        multisample: wgpu::MultisampleState::default(),
        fragment: Some(wgpu::FragmentState {
            module: shader,
            entry_point: Some("fs_mask"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            targets: &[Some(wgpu::ColorTargetState {
                format: wgpu::TextureFormat::R8Unorm,
                blend: Some(wgpu::BlendState {
                    color: source_over,
                    alpha: source_over,
                }),
                write_mask: wgpu::ColorWrites::RED,
            })],
        }),
        multiview_mask: None,
        cache: None,
    })
}

fn final_pipeline(
    device: &wgpu::Device,
    layout: &wgpu::PipelineLayout,
    shader: &wgpu::ShaderModule,
) -> wgpu::RenderPipeline {
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("yu-emote native final pipeline"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module: shader,
            entry_point: Some("vs_final"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            buffers: &[],
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            strip_index_format: None,
            front_face: wgpu::FrontFace::Ccw,
            cull_mode: None,
            unclipped_depth: false,
            polygon_mode: wgpu::PolygonMode::Fill,
            conservative: false,
        },
        depth_stencil: None,
        multisample: wgpu::MultisampleState::default(),
        fragment: Some(wgpu::FragmentState {
            module: shader,
            entry_point: Some("fs_final"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            targets: &[Some(wgpu::ColorTargetState {
                format: TARGET_FORMAT,
                blend: None,
                write_mask: wgpu::ColorWrites::ALL,
            })],
        }),
        multiview_mask: None,
        cache: None,
    })
}

fn vertex_layout() -> wgpu::VertexBufferLayout<'static> {
    wgpu::VertexBufferLayout {
        array_stride: 8 * 4,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &[
            wgpu::VertexAttribute {
                format: wgpu::VertexFormat::Float32x2,
                offset: 0,
                shader_location: 0,
            },
            wgpu::VertexAttribute {
                format: wgpu::VertexFormat::Float32x2,
                offset: 8,
                shader_location: 1,
            },
            wgpu::VertexAttribute {
                format: wgpu::VertexFormat::Float32x4,
                offset: 16,
                shader_location: 2,
            },
        ],
    }
}

fn create_dummy_mask(device: &wgpu::Device, queue: &wgpu::Queue) -> MaskTexture {
    let texture = device.create_texture_with_data(
        queue,
        &wgpu::TextureDescriptor {
            label: Some("yu-emote dummy mask"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::R8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        },
        wgpu::util::TextureDataOrder::LayerMajor,
        &[255u8],
    );
    let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
    MaskTexture {
        _texture: texture,
        view,
    }
}
