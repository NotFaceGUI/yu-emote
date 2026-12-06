# ANGLE runtime provenance

The demo needs an EGL/GLES implementation on Windows. It uses ANGLE's D3D11
backend from the Chromium build that was already present on the development
machine (through Playwright's Chromium package).

Included files:

- `libEGL.dll`, `libGLESv2.dll` — ANGLE runtime, copied from that Chromium
  build. The exact Chromium/ANGLE revision was not recorded by the build
  script; treat these as opaque third-party binaries.
- `libEGL.lib`, `libGLESv2.lib` — import libraries generated from the two DLLs
  with `dumpbin /exports` + `lib /def`.
- `libEGL.def`, `libGLESv2.def`, `.exp` — inputs/outputs of that generation.

They are distributed under ANGLE's BSD-3-Clause license (see `LICENSE`). No
ANGLE source is vendored here. To use another ANGLE build, replace the two
DLLs and regenerate the import libraries, or point the CMake link paths at your
own ANGLE.

The Khronos EGL/GLES headers under `../EGL`, `../GLES2` and `../KHR` are the
standard Apache-2.0/MIT-licensed Khronos headers.
