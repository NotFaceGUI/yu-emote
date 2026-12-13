# serica-player demo

A small Win32 desktop player used to validate the vendored Serica core on real
E-mote models. It is the GUI that was used while bringing up the v2/v4 models;
it is kept here as an interactive demo and regression aid.

- White Win32 UI, model + timeline + variable switching
- CPU compositor or GPU path (ANGLE/EGL direct present)
- Fit / 1:1, canvas override, multiple `--psb` files
- No game assets or keys are included; pass your own paths and `--seed`

This demo links `vendor/serica` directly (GPL-3.0-or-later). It is separate
from the Rust `yu-emote` facade and does not use the kernel's wgpu device; it
is intentionally a standalone C++ validation harness.

## Build

Requirements: Windows, Visual Studio 2022 C++ Build Tools, CMake 3.20+, Ninja.

```bat
demo\serica-player\build.bat
```

The script configures `demo\serica-player\build` and produces:

- `build\serica-player-ui.exe` — Win32 player
- `build\serica-render.exe` — CPU reference renderer (PNG output)

The player needs `libEGL.dll` and `libGLESv2.dll`; the build copies them from
`third_party/angle/bin` next to the executable.

## Player usage

```bat
serica-player-ui.exe --psb model.psb --seed 0x...
serica-player-ui.exe --psb idle.psb --psb action.psb --canvas 1280x720
```

Options:

| Option | Meaning |
|---|---|
| `--psb PATH` | Model to open; repeat for a model list |
| `--seed HEX` | Per-game body key (only for encrypted v2 models) |
| `--canvas WxH` | Fixed canvas instead of the authored screen size |
| `--gpu` / `--cpu` | Force the GLES direct-present path or the CPU compositor |
| `--no-fit` | Disable automatic fitting |

CPU mode is a correctness fallback: it uses Serica's serial compositor and is
much slower than the GPU path (roughly hundreds of ms per 800×1080 frame on
MSVC), so use it for inspection rather than real-time playback.

The window lists timelines and variables on the left; selecting an item
restarts/applies it immediately. The status line reports frame timing.

For the YU-RIS v2 sample, the key is per game. Recover it with the Rust tool:

```bat
cargo run --release --bin psb-key-search -- model.psb
```

## CLI renderer

`serica-render.exe` renders one frame with the CPU compositor and writes a PNG:

```bat
serica-render.exe --psb model.psb --seed 0x... --timeline "待機ループ00" `
  --ticks 30 --canvas 800x1080 --out frame.png
```

Other options: `--scale`, `--coord X,Y`, `--var NAME=VALUE` (repeatable),
`--serial`, `--info`, `--no-base`.

## Licensing

- Demo source: GPL-3.0-or-later (links `vendor/serica`).
- `third_party/angle` contains ANGLE import libraries and runtime DLLs under
  the BSD-3-Clause license; see `third_party/angle/LICENSE` and
  `third_party/angle/PROVENANCE.md`.
- The EGL/GLES headers are the standard Khronos headers.
- Game models and the per-game key are not part of this repository.
