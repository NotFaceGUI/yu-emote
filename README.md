# yu-emote

E-mote (EMT/PSB) runtime for YU-RIS, written in Rust with a vendored C++17
animation core.

The animation core is now [`Serica`](https://github.com/PorisRora/Serica)
(`vendor/serica`, GPL-3.0-or-later). The previous `eluna` runtime, the
`plan`/`soft`/`gpu` renderers and the old player facade have been removed.
Serica supplies PSB v2/v3/v4 parsing, MDF/body decryption, motion/timeline
evaluation, mesh chains, physics, masks and the official-shaped player state.

> E-mote is a 2D character-animation middleware by M2 Co., Ltd. This project is
> not affiliated with M2. It only reads E-mote data files.

## Architecture

```
vendor/serica/            vendored Serica C++17 core (GPL-3.0-or-later)
  PSB v2/v3/v4, MDF/keys, timelines, physics, masks, player state
crates/serica-sys/        C ABI bridge + safe Rust wrapper (all unsafe isolated)
src/serica.rs             SericaEmote: model + CPU compositor
src/player.rs             official IEmoteDevice/IEmotePlayer-shaped facade
src/runtime.rs            Emote alias, TimelinePlayMode, tick rate
src/soft.rs               RenderImage/SoftStats/ViewTransform
src/gpu.rs                wgpu frame types + headless device helper
src/gpu_native.rs         native wgpu executor for Serica GpuFramePlan
src/yuris.rs              YU-RIS EMOTE/EMOTEINFO adapter state
src/bin/*                 psb-info, psb-render, psb-player, psb-bench, psb-plan
```

`yu-emote` keeps `#![forbid(unsafe_code)]`; the FFI boundary lives entirely in
`crates/serica-sys`. The player is thread-affine, matching Serica's contract.

## Status

| Layer | State |
|---|---|
| PSB v2/v3/v4, MDF, per-game body key | ✅ Serica |
| Timelines, variables, physics, blink/mouth/controls, masks, stereovision | ✅ Serica |
| CPU compositor | ✅ `SericaEmote::render_cpu` |
| Native `wgpu` renderer for Serica `GpuFramePlan` | ✅ normal composite, alpha masks, tint, gain, grayscale |
| Exotic blend modes / mosaic / blur | ⏳ reported as unsupported; frame falls back to the CPU compositor |
| YU-RIS `EmoteDevice`/`EmotePlayer` facade | ✅ Serica-backed |
| CLI: `psb-info`, `psb-render`, `psb-player`, `psb-bench`, `psb-plan` | ✅ |
| `psb-key-search` | ✅ raw PSB v2/v3/v4; MDF/LZ4 wrappers must be unwrapped first |
| `psb-dump`, `psb-anim` | ⏳ restore as Serica-native tools (`psb-player --gpu` covers the old `psb-gpu`) |
| Pixel parity vs official `YSEmote.dll` | ⏳ GPU is near-identical; byte parity pending |

## Usage

```bash
# Model summary
cargo run --release --bin psb-info -- /path/to/model.psb

# Encrypted v2 sample: recover the per-game key, then pass it explicitly
cargo run --release --bin psb-key-search -- model.psb
cargo run --release --bin psb-render -- model.psb --key 0x... \
  --timeline sample_00 --time 30 --canvas 800x1080 --out frame.png

# Official-shaped player (CPU, or --gpu native wgpu)
cargo run --release --bin psb-player -- model.psb --timeline 待機ループ00 \
  --ticks 120 --canvas 800x600 --out frame.png
cargo run --release --bin psb-player -- model.psb --gpu --out frame.png

# Native-plan statistics and frame-time benchmark
cargo run --release --bin psb-plan -- model.psb --canvas 800x1080
cargo run --release --bin psb-bench -- model.psb --canvas 800x1080 --frames 120 --gpu
```

`psb-player --gpu` uses the native `GpuFramePlan` renderer when the plan only
needs normal compositing, masks, tint, gain and grayscale. Plans with another
blend mode or a mosaic/blur pass fall back to the CPU compositor; the returned
`GpuStats::native` field says which path ran. On the Windows CPU build the
serial compositor is slow (hundreds of ms at 800×1080), so the native path is
the real-time one.

The per-game E-mote key is **never** hard-coded. CLI tools take `--key`;
tests take `YURIS_EMOTE_KEY`. Do not commit a game key or game assets.

## Demo

`demo/serica-player/` is the Win32 validation player used during bring-up. It
links the same `vendor/serica` core, supports model/timeline/variable switching,
CPU or ANGLE/EGL GPU direct present, and builds two binaries:

- `serica-player-ui.exe` — white-theme desktop player
- `serica-render.exe` — single-frame CPU reference renderer

```bat
demo\serica-player\build.bat
demo\serica-player\build\serica-player-ui.exe --psb model.psb --seed 0x...
```

See [`demo/serica-player/README.md`](demo/serica-player/README.md) for options
and the ANGLE runtime provenance. `demo/make_demo.py` is the older HTML
gallery generator; it predates the Serica cutover and still expects the removed
`psb-anim` CLI, so it is kept only as reference until that tool is restored.

## Building

`crates/serica-sys` builds `vendor/serica` with CMake (C++17). The `cmake` crate
is a build dependency; on Windows the MSVC Build Tools CMake is auto-detected.
C++ objects are built in Release to keep one MSVC CRT/`_ITERATOR_DEBUG_LEVEL`
across the bridge and the library.

The vendored core carries three local fixes, documented in
`vendor/serica/PROVENANCE.md`:

1. PSB v2 timelines may omit `diff`; treat absence as 0.
2. `spec: win` `RGBA4444` decodes as `D3DFMT_A4R4G4B4`.
3. `images.hpp` includes `<string>` so MSVC include order is not significant.

## Licensing

This project is **not clean-room**. The combined work is
**GPL-3.0-or-later** because it embeds Serica.

- [`Serica`](https://github.com/PorisRora/Serica) — vendored at commit
  `cfa8d385816a5d7083efbc37df7ed28a72539298`, GPL-3.0-or-later. See
  `vendor/serica/LICENSE` and `vendor/serica/PROVENANCE.md`.
- [`FreeMote`](https://github.com/UlyssesWu/FreeMote) (CC BY-NC-SA 4.0) —
  format facts and visual oracle only; no code incorporated.
- [`Chocola-X/NekoWebShow`](https://github.com/Chocola-X/NekoWebShow) (AGPL-3.0)
  and [`reAAAq/KrKr2-Next`](https://github.com/reAAAq/KrKr2-Next) (GPL-3.0) were
  inspected as behavioral references only; no code was copied.

Files originally authored for this project remain available under MIT OR
Apache-2.0 where their notices say so. See `NOTICE`, `LICENSE-GPL-3.0`,
`LICENSE-MIT` and `LICENSE-APACHE`.

Game assets used for local verification (the YU-RIS sample and the Nekopara
`*.pure.psb` files) remain the property of their respective rights holders and
are not included in this repository.

The official `YSEmote.dll` / `emotedriver.dll` are used only as an
interoperability oracle; no official code or shader source is copied.

## Related

- YU-RIS kernel: <https://github.com/NotFaceGUI/yuris-kernel>
- E-mote audit/evidence ledger (in the kernel repo): `docs/emote-parity.md`
