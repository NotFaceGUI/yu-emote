<p>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/brand/logo-dark.png">
    <img src="./docs/brand/logo-light.png" alt="Serica" width="320">
  </picture>
</p>

# Serica（轻绡）

Serica（轻绡）是 E-mote（PSB v2 / v3 / v4）动态立绘格式的独立 C++17 兼容渲染库，提供模型解析、播放器状态与时间轴、CPU 直线 RGBA8 渲染以及可选的 OpenGL ES（GLES2 / GLES3）GPU 渲染器。**不包含任何商业游戏资产。**

- **协议**：GNU General Public License v3.0 or later（`GPL-3.0-or-later`，详见 [LICENSE](LICENSE)）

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

## Android 共享库集成

在 Android 上使用 NDK r28 与 `-DANDROID_STL=c++_shared` 构建并安装：

- 安装产物提供 `libserica.so` 及 `Serica::Motion` / `Serica::Gles` / `Serica::Headers` 目标；
- 支持按需加载的宿主（如 [Selenis](https://github.com/PorisRora/Selenis)）可仅在编译期链接 `Serica::Headers`，运行时通过 `dlopen("libserica.so")` 解析 `<serica/runtime_api.hpp>` 中的 `serica_query_runtime_api`（校验 `serica::runtime_abi_v1` 版本与结构体尺寸）后使用。

## 许可

Serica 源码采用 **GNU GPL-3.0-or-later**（见 [LICENSE](LICENSE)）。
