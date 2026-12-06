# YU-RIS host integration

> **Migration note (2026-12):** the animation core is now the vendored Serica
> C++17 runtime (`vendor/serica`, GPL-3.0-or-later). The previous `eluna`
> runtime and the `plan`/`soft`/`gpu` renderers have been removed. This document
> is retained for the audit trail; current API/architecture notes are in
> `README.md` and `vendor/serica/PROVENANCE.md`.

This is the contract for wiring `yu-emote` into the YU-RIS kernel. The kernel's
M0 decision is **RGBA texture + layer transform**, not a new `Op::Emote`; this
document describes that path.

The official `IEmoteDevice`/`IEmotePlayer` method shape is preserved by the
[`player`](official-api.md) facade. Use it for new host code; `SericaEmote`
remains available for tools that need raw model/timeline state or the CPU
compositor.

## Recommended: official-shaped device/player

```rust
use yu_emote::{EmoteDevice, EmoteDeviceOptions};

// Once, on the kernel's existing wgpu device:
let mut emote_device = EmoteDevice::new(
    ctx.device.clone(),
    ctx.queue.clone(),
    EmoteDeviceOptions { screen: [800, 600], ..Default::default() },
)?;

// Per character:
let mut emote = emote_device.create_player(&psb_bytes, key, None)?;
emote.set_canvas(viewport_w, viewport_h);
// M0 path: leave the outer view unset and let the compositor place this
// texture. `set_view` is for rendering directly into final screen space.
emote.play_timeline("待機ループ00", 0)?;
// Optional: textures are already uploaded; drop the CPU copies.
emote.release_decoded_textures();

// Per frame:
emote.progress(delta_seconds * 60.0)?;
if emote.is_modified() {
    let frame = emote.render()?; // wgpu::TextureView over Rgba8Unorm
    // composite frame.view with the E-mote layer transform
    emote.clear_modified();
}
```

The player exposes the official vocabulary (`show`/`hide`, `set_coord`,
`set_scale`, `set_rot`, `set_variable`, `play_timeline`, `progress`,
`render`, ...). `EmoteDevice::capability()` is `Capability::Ready`. See
[`official-api.md`](official-api.md) for the complete mapping and the
explicitly unsupported methods.

`EmotePlayer::render()` executes Serica's native frame plan on the player's
`wgpu` device. Atlases are uploaded lazily and cached by native identity;
per-mesh vertex/uniform buffers and mask textures are reused across frames.
`GpuStats::native` reports which path ran. A plan with a blend mode or
mosaic/blur pass the native executor does not cover falls back to the CPU
compositor and upload; on MSVC that fallback is much slower, so log the flag.

`render_cpu()` always stays available as the deterministic oracle; it does not
depend on the GPU target.

## Device sharing

The kernel already owns `yu-render/wgpu`'s `GpuContext`. Construct the E-mote
device on the same device and queue:

```rust
let mut emote_device = yu_emote::EmoteDevice::new(
    ctx.device.clone(),
    ctx.queue.clone(),
    EmoteDeviceOptions { screen: [800, 600], ..Default::default() },
)?;
```

`EmoteDevice` does not create a second instance/adapter. Target format is
`wgpu::TextureFormat::Rgba8Unorm`, matching `yu-backend-wgpu::TARGET_FORMAT`
and its gamma-space (non-sRGB) blending.

For headless CLI/tests only:

```rust
let (device, adapter_info) = yu_emote::EmoteDevice::headless(options)?;
```

## Per-model setup

1. Obtain the `.psb` bytes from `yu-vfs` (the `SP.ST` path or the character
   object resolved by `EMOTE`).
2. Supply the per-game key only from configuration/`YURIS_EMOTE_KEY`; never
   hard-code it in the kernel.
3. `emote_device.create_player(bytes, key, None)?` for the GPU path, or
   `EmotePlayer::from_bytes(bytes, key, None, options)?` for CPU-only work.
4. Set the canvas to the character's on-screen rectangle.

The model is heavy to build (PSB parse + scene evaluation). Create it off the
critical path or behind a loading transition.

## Per-frame path

```rust
// 1) Advance the native 60 Hz timeline/physics.
player.progress(delta_ticks)?;

// 2) Render the native plan and hand the texture view to the compositor.
let frame = player.render()?;
if !frame.stats.native {
    // The plan used an unsupported blend/spatial feature and took the CPU
    // fallback; record it for diagnostics.
}
compositor.draw(frame.view, layer_transform);

// 3) Clear the facade dirty bit after compositing.
player.clear_modified();
```

Use `player.set_view(Some(view))` when the host camera should replace Serica's
authored framing; otherwise the model's own screen/player transform is used.

```rust
let view = soft::ViewTransform {
    scale,
    rotation: 0.0, // radians
    offset,
};
```

`ViewTransform::player(center, coord, scale, rot)` builds the official player
transform, and `ViewTransform::compose` folds it under a host camera.
`EmotePlayer::set_view(Some(view))` installs a **screen-space** outer camera
applied to Serica's player transform; it is not a model-space fit. Leave it
`None` to keep the model's authored screen and player transform.

Choose the canvas to match the character's on-screen rectangle. Rendering a
full 800×600 target is fine; a tight character-sized target is cheaper and the
host places it with its layer transform. `ViewTransform::fit_bounds` is only
for previews.

## Compositor handoff

The kernel's `CompositorFrame`/`Op` currently has no external-texture variant.
The M0-compatible options are:

1. **Host composite (smallest kernel change).** Render E-mote to its own
   `TextureView`, then draw it in the host's final pass at the E-mote layer's
   position and z-order. No `yu-gfx` change.
2. **External texture key (additive contract).** Add a backend-neutral
   `TextureRef::External(ExternalTextureId)` and a host registry mapping IDs to
   `wgpu::TextureView`. Both `yu-backend-soft` and `yu-backend-wgpu` resolve it
   at draw time. This keeps z-order inside `CompositorFrame`; it needs a design
   section and owner approval because it touches the shared contract.
3. **`Op::Emote`** is explicitly rejected by the kernel's M0 decision.

Until one is implemented, `SYSTEMINFO[EMOTE]` must stay `0`. Set it to `1`
only when the host can actually present the character.

## EMOTE / EMOTEINFO mapping

The VM emits `Domain::Emote` with named arguments. The host adapter should map:

| Input | Runtime call |
|---|---|
| numeric `BUST`/`HAIR`/`PARTS`/`SMOOTH`/... | `EmotePlayer::apply_yuris_emote(&state, time_ms)`; each name is passed through as a PSB variable when the model exposes it |
| string timeline/motion name | the same call plays a string value that exactly matches a timeline label |
| visible/flag | `show()/hide()` |
| unknown name | recorded on `YurisEmote` and reported as skipped, never guessed |
| `EMOTEINFO` | `query_info` for the evidenced numeric fields; other fields stay explicit errors |

`EMOTE`'s `TIME` is milliseconds. `apply_yuris_emote` applies the official
`× 0.06` (`60/1000`) conversion, so it expects milliseconds and produces
native 1/60-second ticks. Do not multiply by 60 again.

Parameters are passed through **by name**. The ERIS corpus shows
`BUST`/`HAIR`/`PARTS` (128) and `SMOOTH` (1); those are PSB variable labels,
not the official `SetHairScale`/`SetBustScale` multipliers, so the adapter does
not reinterpret them. A model that lacks a label yields a skipped entry.

## Threading and stack

Serica's `PsbModel`, `EmoteSurfaceProducer` and player state are owner-thread
affine. Create, advance and render a player on one thread; `EmotePlayer` is
`!Send` to enforce that at compile time. The CPU compositor is shallow enough
that the old recursive-scene stack requirement no longer applies, but keep the
host's normal render-thread stack.

## Licensing

The combined work is **GPL-3.0-or-later** because it statically links the
vendored Serica core. The previous `eluna`/MPL-2.0 note is obsolete; see
`NOTICE`, `LICENSE-GPL-3.0` and `vendor/serica/PROVENANCE.md`.
