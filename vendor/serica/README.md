<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/brand/logo-dark.png">
    <img src="./docs/brand/logo-light.png" alt="Serica" width="340">
  </picture>
  <p><strong>独立 C++17 E-mote（PSB v2 / v3 / v4）动态立绘解算与双后端渲染引擎</strong></p>
  <p>
    <a href="https://github.com/PorisRora/Serica/actions/workflows/ci.yml"><img src="https://github.com/PorisRora/Serica/actions/workflows/ci.yml/badge.svg" alt="Serica Linux CI"></a>
    <a href="https://github.com/PorisRora/Serica/releases/latest"><img src="https://img.shields.io/github/v/release/PorisRora/Serica?color=6B7F99" alt="Latest Release"></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" alt="License: GPL-3.0-or-later"></a>
    <img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg" alt="C++17">
    <img src="https://img.shields.io/badge/GLES-2%20%2F%203-5586A4.svg" alt="OpenGL ES 2 / 3">
  </p>
</div>

---

**Serica（轻绡）** 是面向 E-mote（PSB v2 / v3 / v4）动态立绘格式的独立 C++17 兼容渲染库，从二进制文档解析、骨骼物理与多时间轴解算到 CPU / OpenGL ES 双后端合成完整自研。**不包含任何商业游戏资产。**

- **协议**：GNU General Public License v3.0 or later（`GPL-3.0-or-later`，详见 [LICENSE](LICENSE)）
- **配套引擎**：**[Selenis（素月）](https://github.com/PorisRora/Selenis)**（Android 端按需 `dlopen("libserica.so")` 加载）

---

## 技术架构与渲染管线

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/brand/architecture-dark.svg">
    <img src="./docs/brand/architecture-light.svg" alt="Serica 动态立绘解算与渲染管线" width="100%">
  </picture>
</p>

- **全链路动态立绘解算**：完整覆盖 PSB v2 / v3 / v4 容器解析、MDF 压缩包解码、控制图求值、多时间轴混合与过渡、自动眨眼、骨骼物理摆动、风场扰动、立体视角（Stereovision）与多图层网格组合。
- **跨平台确定性浮点约束**：在 `psb_physics`、`psb_mesh_combinator`、`psb_wind`、`psb_blink`、`psb_stereovision`、`psb_controls` 等核心翻译单元显式关闭浮点融合收缩（GNU/Clang `-ffp-contract=off`，MSVC `/fp:strict`），消除 ARM64 与 x86_64 之间的 FMA 漂移。
- **双后端合成与热点缓存**：
  - **CPU 后端**：提供精确的直线 RGBA8 合成结果，便于离线验证与无 GPU 环境的像素级对账；
  - **GLES 后端**：同时兼容 OpenGL ES 2.0 与 3.0，内置纹理池复用（`gles_texture_pool`）、网格变形缓存（`psb_grid_cache`）与帧签名去重（`psb_frame_signature`），显著减少重复网格构建与显存抖动。
- **零侵入式 `dlopen` 集成**：Android 端构建为 16 KiB 页对齐的 `libserica.so`（支持 `-DSERICA_THIN_LTO=ON`），通过版本化结构体 `serica::runtime_abi_v1`（`serica_query_runtime_api`）向宿主暴露接口；宿主无需强链接即可按需加载。

---

## 桌面构建与安装

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
cmake --install build --config Release --prefix install
```

在下游工程中通过 CMake 引入：

```cmake
find_package(Serica CONFIG REQUIRED COMPONENTS Motion)
target_link_libraries(my_app PRIVATE Serica::Motion)
```

- 包含 `<serica/motion.hpp>`，通过 `read_psb_model` 读取模型并调用 `make_psb_surface_producer` 创建动画实例。
- 设置 `-DSERICA_GLES=ON` 可同时启用 `Serica::Gles` GPU 渲染器（桌面端需 pkg-config 可见的 EGL/GLES 开发包；Android 端使用 NDK 系统库）。

---

## Android 共享库集成

在 Android 上使用 NDK r28 与 `-DANDROID_STL=c++_shared` 构建并安装：

- 安装产物提供 `libserica.so` 及 `Serica::Motion` / `Serica::Gles` / `Serica::Headers` 目标；
- 支持按需加载的宿主（如 [Selenis](https://github.com/PorisRora/Selenis)）可仅在编译期链接 `Serica::Headers`，运行时通过 `dlopen("libserica.so")` 解析 `<serica/runtime_api.hpp>` 中的 `serica_query_runtime_api`（校验 `serica::runtime_abi_v1` 版本与结构体尺寸）后使用。

---

## 许可

Serica 源码采用 **GNU GPL-3.0-or-later**（见 [LICENSE](LICENSE)）。
