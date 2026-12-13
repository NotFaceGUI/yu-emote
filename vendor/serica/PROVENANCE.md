# Vendored Serica

This directory contains the C++17 E-mote runtime `Serica` copied from upstream.

- Upstream: <https://github.com/PorisRora/Serica>
- Commit: `cfa8d385816a5d7083efbc37df7ed28a72539298` (v0.1.1)
- License: GNU General Public License v3.0 or later (see `LICENSE`)
- CMake project: `Serica` 0.1.1 (`Serica::Motion`, optional `Serica::Gles`)

## Why it is vendored

`yu-emote` is replacing its previous `eluna`-based animation core with Serica.
Serica supplies the PSB v2/v3/v4 reader, MDF/body decryption, motion/timeline
evaluation, mesh chains, physics, masks, player state and the official-shaped
`EmotePlayer` API. Keeping the source in-tree lets this project modify the core
for YU-RIS behavior and keeps the exact corresponding source available under the
GPL.

The Rust side is a host adapter (`crates/serica-sys` plus `yu-emote`). It does
not reimplement the animation runtime.

## Local modifications

Only these changes are applied to the vendored source:

1. `src/psb_model.cpp`, `timeline()`: allow a missing `diff` field and default it
   to 0. YU-RIS PSB v2 writers omit `"diff"` on ordinary (non-differential)
   timelines; the official Rev3294 runtime treats absence as 0. Serica's strict
   `field()` previously rejected those files.

2. `src/psb_model.cpp`, `packed_pixel()` for `RGBA4444` with `spec: win`/`nx`:
   decode `D3DFMT_A4R4G4B4` natively (alpha in bits 15..12, then R/G/B). The
   previous field swap mapped the 4444 word to a different producer's layout and
   produced wrong colors/alpha on the YU-RIS 0.495 v2 sample.

3. `include/serica/images.hpp`: include `<string>`. The header uses
   `std::string` in `RgbaImage` and previously compiled only when another header
   happened to include `<string>` first. This is an MSVC include-order fix.

4. `include/serica/emote_surface_producer.hpp` and `src/psb_player.cpp`: add an
   optional `frame_plan(width, height)` producer method. The PSB producer
   returns the current `GpuFramePlan` built with `prepare_cached_gpu_frame`, so
   an external renderer (the host's wgpu device) can draw the native plan
   without the CPU compositor. The plan pins its model and atlases; no pixel
   data is copied. A hidden player yields an empty plan with a transparent
   clear. This is additive: the default implementation returns `nullptr`.
   The plan is returned through a shared owner so the producer can cache an
   unchanged pose without copying the mesh buffers.

5. `src/psb_player.cpp`, `src/psb_compositor.cpp`,
   `src/psb_compositor.hpp`, `src/psb_physics.cpp`, `src/psb_physics.hpp`:
   performance-only changes. Physics asks the player for the sorted labels its
   bindings actually read; `PointPath` compiles the immutable set of motion
   layers that can lead to those labels, so the per-frame point-only scene
   traversal prunes unrelated branches. PointShapes and GpuFramePlan are
   cached for an unchanged pose, and the point-only sprite path skips work
   whose result is discarded. Rendering output is unchanged; parity was checked
   on PSB v4 samples.

Any further change must be recorded here. The complete GPL text is in
`LICENSE`; `yu-emote` as a whole is distributed under GPL-3.0-or-later while
these vendored files remain under their original GPL grant.

## Updating

The copy was made from the pinned upstream commit without `.git`.
To update, copy the new upstream tree over this directory, re-apply the local
patches above, and update this file. If the tree is later converted to a git
subtree, use `git subtree pull --prefix vendor/serica <remote> <commit>` and
record the new commit here.
