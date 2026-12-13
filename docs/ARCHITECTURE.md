# yu-emote architecture

> **Migration note (2026-12):** the animation core is now the vendored Serica
> C++17 runtime (`vendor/serica`, GPL-3.0-or-later). The previous `eluna`
> runtime and the `plan`/`soft`/`gpu` renderers have been removed. This document
> is retained for the audit trail; current API/architecture notes are in
> `README.md` and `vendor/serica/PROVENANCE.md`.

## Current rendering path (2026-12)

```text
Serica Player (vendor/serica)
  └─ EmoteSurfaceProducer::frame_plan() -> GpuFramePlan
        meshes (vertices, atlas rect, gain, clips), ordered mask/color ops
              │
              ▼
crates/serica-sys::Plan          owned native snapshot + atlas RGBA
              │
              ▼
src/gpu_native.rs                wgpu executor on the host device
  atlas cache, persistent mesh buffers/uniforms, R8 mask passes,
  premultiplied color pass, final unpremultiply into Rgba8Unorm
              │
              ▼
EmotePlayer::render() -> GpuFrame { TextureView, GpuStats }
```

The first native executor covers the ordinary character profile: normal
alpha compositing, alpha-coverage masks, per-vertex tint, gain, grayscale and
opacity. If a plan contains another blend mode or a mosaic/blur pass, the frame
is rendered by Serica's CPU compositor instead and `GpuStats::native` is
`false`. On MSVC the CPU compositor is serial and much slower, so the native
path is the real-time path for the kernel.

## Goals

- Faithful, deterministic E-mote runtime for YU-RIS: PSB model data,
  parameters/motions, mesh deformation and rendering.
- One animation implementation, not a project-local approximation. The
  vendored `eluna` runtime owns scene evaluation; this project adapts data,
  rendering and YU-RIS integration around it.
- Clear separation between **E-mote runtime** and **YU-RIS glue**.

## Non-goals (for now)

- Authoring/editing E-mote models or producing `.psb` for the closed runtime.
- Reusing M2's binaries or the non-commercial FreeMote WebGL runtime in the
  deliverable. They are oracles only.
- Guessing schema fields or animation semantics without evidence.

## Layers

```text
┌──────────────────────────────────────────────────────────────────┐
│ vendor/eluna  (MPL-2.0, upstream 9a00029)                        │
│   psb        PSB/MDF parse, decryption, resources                │
│   emote      schema, motion scenes, mesh chain, anchors, clips   │
│   runtime    timelines, transitions, loops, physics, controls    │
│   sdk        EmoteRuntime (SDK-shaped player state machine)      │
└──────────────────────────────┬───────────────────────────────────┘
                               │ evaluated EmoteStaticScene
┌──────────────────────────────┴───────────────────────────────────┐
│ yu-emote                                                         │
│                                                                  │
│  psb       YU-RIS loader, explicit per-game key, resources       │
│  runtime   Emote<EmoteRuntime + PsbDocument> convenience layer   │
│  texture   RGBA4444 / 32-bpp spec order / RL / PNG decode        │
│  plan      sprite scene -> textured triangle draw list           │
│  soft      deterministic CPU rasterizer (blends, clip, masks)    │
│  gpu       wgpu backend on a host-owned device                   │
│  player    official IEmoteDevice/IEmotePlayer-shaped facade      │
│  yuris     EMOTE/EMOTEINFO, capability, suspend, dirty           │
│  bins      psb-info, psb-dump, psb-key-search, render, anim      │
└──────────────────────────────────────────────────────────────────┘
```

`plan`/`soft` never re-evaluate animation. They consume the sprite list,
world transforms, mesh patches and `DrawFrameInfo` produced by eluna, so the
runtime semantics (transitions, loops, joins, physics) are shared with the
reference implementation.

`player` is the host-facing layer: it keeps the official method vocabulary
(`Show`, `SetCoord`, `SetVariable`, `PlayTimeline`, `Progress`, `Render`) over
`Emote` + `GpuRenderer`, applies the official player transform to the view,
and publishes an explicit support ledger for methods that are state-only or
unimplemented. See [`official-api.md`](official-api.md).

## YU-RIS glue: suspension and optimization

YU-RIS has its own task scheduler and redraw policy. The adapter exposes:

- `Capability` → mirrored to `SYSTEMINFO[EMOTE]`; `Ready` when the runtime and
  renderer are linked, `DataOnly` for inspection-only hosts.
- `suspend()` / `resume()`: freezes the deterministic clock. A suspended
  character keeps its last pose (engine behavior per the ERIS manual).
- `tick(dt_ms) -> bool` and `take_dirty()`: the host can skip E-mote work and
  re-compositing when nothing changed.
- Parameter recording by name; unknown names are retained, never coerced.

This stays outside the runtime: other hosts can drive `EmoteRuntime` with
their own scheduler.

## PSB body encryption

YU-RIS E-mote files often have a clean header (`flags == 0`) but an encrypted
value body. `PsbDocument::from_bytes(bytes, key)` passes an explicit
`PsbDecryptionKey::emote_key(key)` to the vendored parser. `psb-key-search`
covers the single-DWORD key space. The key is **per game** and is never
hardcoded in the library; tests read it from `YURIS_EMOTE_KEY`.

## Rendering

`plan` reproduces the reference `eluna_player` vertex contract:

- rectangle → center-relative scale → rotation → world transform;
- 4x4 Bezier patch sampling for `mesh.bp`;
- four corner colors in `0xRRGGBBAA` order with alpha × layer opacity;
- native emission order (`DrawFrameInfo`).

`soft` rasterizes with barycentric coverage and bilinear sampling, then applies
the native texture stage (MODULATE2X, modes 3/4 premultiply, mode 5
complement), the D3D9 blend table (`sub_1041A190`), type-7 clip rectangles and
type-12 wipe. Inner stencil owners are resolved from eluna's structural
`native_draw_key` chain and rasterized into union coverage buffers. Outer
stencil phases, feedback history and particles are reported as skipped.

## Performance

`soft` splits the canvas into horizontal bands. Each worker owns its rows for
the entire frame, so item/triangle order and per-pixel blending are unchanged;
only pixel ownership changes. Triangle setup uses incremental edge functions
and per-row absolute barycentric weights (required for byte-identical output
across thread counts). Source-over has transparent/opaque fast paths, and the
plan builds item vertices in parallel and caches model-space bounds.

At 800×600 the measured frame is ~10–11 ms (tick ~7–8 ms, plan ~0.9 ms, raster
~2–3 ms) on a 16-thread host, versus 24.7 ms for the pre-optimization
single-thread path. The scene rebuild/physics tick is now the bottleneck and is
single-threaded inside `eluna`; further gains require runtime-side caching, a
pipeline that overlaps tick and raster, or a GPU offscreen pass.

## wgpu backend

`gpu.rs` renders the same `RenderPlan` with the kernel's target format
(`Rgba8Unorm`, no sRGB conversion) and can share the kernel's
`wgpu::Device`/`wgpu::Queue` through `GpuRenderer::new`. Each frame produces a
fresh `TextureView` over a cached target texture; the kernel can bind it as a
normal texture and composite it with its own layer transform (the M0
"RGBA texture + layer transform" decision).

- one vertex/index buffer per frame, one indexed draw per item;
- separate pipelines for native blend modes 0..5;
- the same MODULATE2X / mode 3/4/5 texture stage as `soft`;
- type-7 clip and type-12 wipe;
- inner stencil owners as full-canvas coverage textures rendered with MAX
  blending, multiplied in the color fragment shader. Multi-mask items use the
  first owner and are counted in `GpuStats`; outer stencil reference counting
  remains unimplemented in both backends.

Measured GPU submit cost is ~2.4–2.7 ms at 800×600 and 900×1400 (CPU-side
vertex conversion/upload dominates), versus 2.1–2.6 ms CPU raster at 800×600
and 6.8 ms at 900×1400. `eluna`'s single-threaded tick (~7–8 ms) remains the
frame ceiling.

## Stack size

eluna scene evaluation is recursive (nested motions, mesh chains). Debug builds
need a large stack; `.cargo/config.toml` sets a 32 MiB main-thread stack for
`x86_64-pc-windows-msvc` and `RUST_MIN_STACK=33554432` for tests. Library
consumers on other targets should run the runtime on a thread with a comparable
stack.

## Evidence rules

1. Official engine behavior / official DLL output (oracle).
2. Official data (`emote_test.psb`) and the SDK manual.
3. Reference implementations: `eluna` (vendored runtime), `eluna_player`
   (renderer math), FreeMote/NekoWebShow/KrKr2-Next as behavioral references.
4. No evidence → explicit `Unsupported`/`NotReady`, never a guessed value.

## Milestones

- **M1 (done)** PSB v2/v4 data, `RGBA4444`/`RGBA8`/RL textures, per-game key,
  deterministic dumps, YU-RIS adapter.
- **M2 (done via eluna)** timeline command streams, transitions/easing,
  authored loops, DPLAY, nested motions, mesh chain, anchors, clips, joins,
  physics, clamp/eye/selectors. `psb-anim` starts authored loops at `loopBegin`
  and can settle complete loops before recording.
- **M3 (renderer bridge done)** scene → draw plan, native blends, MODULATE2X,
  clip, wipe, inner masks, PNG/WebM output, wgpu backend, and the
  official-shaped `EmoteDevice`/`EmotePlayer` host facade
  (`docs/official-api.md`). Static-frame parity against `eluna_player` is
  ~0.3/255 mean absolute RGB error (edge/gamma only). Outstanding: outer
  stencil reference counting, particles, feedback, stereovision composition,
  timed color/grayscale, pixelate.
- **M4** parity against official `YSEmote.dll` screenshots with declared
  per-channel thresholds.

## Licensing

The combined project is **GPL-3.0-or-later** because it statically links the
vendored Serica core (`vendor/serica`, GPL-3.0-or-later). `vendor/eluna` has
been removed; `src/key_search.rs` ports its MPL-2.0 PSB key-search structure and
is distributed within this GPL work. FreeMote (CC BY-NC-SA) and NekoWebShow
(AGPL-3.0) / KrKr2-Next (GPL-3.0) are references only, not dependencies. See
`NOTICE`, `LICENSE-GPL-3.0` and `vendor/serica/PROVENANCE.md`. The paragraphs
above this section describe the pre-Serica implementation and are retained as
an audit trail.
