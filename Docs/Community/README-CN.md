# Atom Engine

[English](../../README.md) | [中文](README-CN.md)

***

**Atom** 是一个使用 **C++23** 编写、基于 **SDL3 + SDL_GPU** 的模块化 **2D/3D 游戏引擎基础**，旨在提供现代、清晰、轻量化的开发体验。

> 首个 Atom SDK 已经发布了，欢迎使用与讨论：[Atom SDK 0.1.0](https://github.com/Romi-Brooks/Atom/releases/tag/v0.1.0)

> **活跃开发在 [`dev`](https://github.com/Romi-Brooks/Atom/tree/dev) 分支进行。**
>
> API 和架构可能会发生变化。欢迎反馈和贡献。

***

## 快速开始

### 前置依赖

- CMake >= 3.20
- Ninja
- Git
- C 编译器和支持 C++23 的 C++ 编译器
- 提供 `glslc`、`spirv-val` 的 Vulkan Shader 工具
- *Windows 默认生成 D3D12 Shader，另需 DXC 和 `spirv-cross`*
- *macOS 默认生成 Metal Shader，另需 `spirv-cross`*


### 构建

先获取仓库及固定版本的第三方依赖：

```bash
git clone --recurse-submodules https://github.com/Romi-Brooks/Atom.git
cd Atom
```

Windows （MSVC）：至今，Atom的构建只是在MinGW上，如果你使用MSVC，可能会遇到无法正常编译通过的情况，欢迎提出Issue与社区讨论，或是提交PR修复此问题。

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Windows （MinGW）：

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Linux（GCC + Ninja）：

先安装构建工具、Shader 工具和 SDL3 的系统开发库（Ubuntu）：

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential git make cmake ninja-build pkg-config \
  glslc spirv-tools \
  libasound2-dev libpulse-dev libx11-dev libxext-dev \
  libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxtst-dev \
  libxss-dev libxkbcommon-dev libdrm-dev libgbm-dev \
  libgl1-mesa-dev libgles2-mesa-dev libegl1-mesa-dev libdbus-1-dev \
  libfribidi-dev libibus-1.0-dev libthai-dev \
  libudev-dev libusb-1.0-0-dev libwayland-dev \
  wayland-protocols libdecor-0-dev
```

> 其中 `glslc` 用于把 GLSL 编译为 SPIR-V，`spirv-tools` 提供 `spirv-val`。其余开发包用于 SDL3 的 X11、Wayland 和音频功能。如果某个可选驱动不可用，SDL3 会在配置时自动关闭该驱动。

配置并构建：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
  
cmake --build build --parallel
```

着色器：

在Windows下，着色器将会被编译如下格式：`DXIL`、`HLSL`与`SPIR-V`，用于测试全平台着色器编译是否正常，Linux下默认只生成 SPIR-V。这与 [AtomShaders.cmake](../../Engine/Atom/Presentation/Render/Shader/AtomShaders.cmake)配置相关，如果你只想编译你所开发的平台，请在此文件设定关闭。

如果已有着色器产物时：使用 `ATOM_PRECOMPILED_SHADER_DIR` 来避免重复编译。

调试层：

Debug、RelWithDebInfo 和启用此选项的构建默认输出终端日志，Release 构建默认关闭Debugger调试层；如果需要：可指定 `-DATOM_ENABLE_DEBUGGER=ON` 启用调试覆盖层。

### 运行测试（CTest）

默认构建 Atom 自身的测试。可通过 `ATOM_BUILD_TESTS=OFF` 关闭。

```bash
ctest --test-dir build --output-on-failure --timeout 90
```

### 应用程序图标

Windows 会从可执行文件的 PE 资源中读取程序图标，所以图标是**编译进二进制程序内部**，而不是作为单独文件和程序放在一起。把 `ICON` 参数传给 `atom_application`：

```cmake
add_executable(YourApplication ${sources})
target_link_libraries(YourApplication PRIVATE Atom::Runtime)
atom_application(YourApplication WINDOWED ICON YourApplication/Icon/Path)
```

这个辅助命令会自动生成简短的 `.rc` 资源脚本，将它编译进目标程序；并且当 `.ico` 图标文件改动时，会重新链接生成可执行文件。

建议使用**包含多种尺寸的 .ico 文件**。这样文件资源管理器、任务栏、高 DPI 标题栏都能使用原生位图，而不是拉伸缩放后的模糊图片。 这一份图标资源同时也会作为窗口图标：SDL3 会从可执行文件里的第一个图标组来注册窗口类。

`ICON` 参数需要 RC 语言支持；在 Windows 平台上，顶层构建脚本以及已安装的 `AtomConfig.cmake` 已经默认开启该支持。 

> 非 Windows 平台的构建会直接忽略这个参数，因为这类系统的桌面图标由软件包元数据提供，并不内嵌在程序二进制文件中。

### 基于 SDK 的开发

在配置你的游戏项目时，把 `CMAKE_PREFIX_PATH` 设置为 SDK 的安装前缀。

Atom Engine 的程序入口是 `<Atom/AtomMain.hpp>` 里的 `atom::platform::ApplicationMain`，建议使用该入口，而不是自己实现 `main`。

### SDK 分发

Atom SDK 的发布遵循以下规则：

- 版本使用 `v<版本号>` 作为标签（例如 `v0.1.0`），资源包命名为 `Atom-<version>-<toolchain>-x64-Release.zip`
- 每个资源包附带 `SHA256SUMS.txt`

在 [Atom SDK Release](https://github.com/Romi-Brooks/Atom/releases) 发布页提供了两种 SDK 分发包，**请选择与你的编译器和 C++ ABI 匹配的一种**：

- Windows MinGW GCC（MSYS2 UCRT64）
- Linux GCC 14（libstdc++，基于 Ubuntu 24.04 构建）

这些二进制包要求使用兼容的 C++ ABI。如果你要使用别的 ABI（例如 MSVC、目标为 MSVC 的 clang-cl，或是搭配 libc++ 的 Linux Clang），就需要用你游戏项目对应的工具链**从源码编译 SDK**：
> 注意：至今，Atom的构建只是在MinGW和GCC上，如果你使用MSVC等其他编译器，可能会遇到无法正常编译通过的情况，欢迎提出Issue与社区讨论，或是提交PR修复此问题。

使用和目标游戏项目**完全一致的工具链、配置**编译出可安装的 SDK。静态库包、动态库包要分开使用构建目录与安装前缀：

> 使用多配置生成器（如 Visual Studio）时，路径中间会多一层配置名，即 `<build>/sdk/<CONFIG>/shared`。

动态链接库：
```sh
cmake -S . -B build-shared -G Ninja -DCMAKE_BUILD_TYPE=Release -DATOM_BUILD_SHARED=ON
cmake --build build-shared --parallel
cmake --install build-shared --prefix sdk-shared
```
> 在 Windows 上使用**动态库包**时，CMake 会把 SDK 的进程退出清理逻辑编进使用该包的可执行程序，即使程序自带 `main` 也一样，以便在 DLL 卸载前完成运行时收尾。

静态链接库：
```sh
cmake -S . -B build-static -G Ninja -DCMAKE_BUILD_TYPE=Release -DATOM_BUILD_SHARED=OFF -DATOM_ENABLE_DEBUGGER=ON
cmake --build build-static --target AtomSdkArchive --parallel
cmake --install build-static --prefix sdk-static
```
> 静态版 SDK 提供一个合并后的静态库：`libAtom`。它把引擎模块和随附的第三方静态库合并在一起，入口库（`Atom::Entry`，Windows 上还有 `Atom::EntryWindowed`）仍然单独提供。

使用`-DATOM_STAGE_SDK=ON`后，构建默认目标时会把 SDK 安装到`<build>/sdk/shared`（静态包则为` <build>/sdk/static`）。
或者使用`cmake --install <build-type> --prefix <path>` 生成到指定目录。

***

## 有关Atom

### 目录与 API

- `cmake/` — 构建 SDK 与分发
- `Engine/` — Atom 引擎库核心
- `Example/` — 可运行的示例
- `Tools/` — 独立工具
- `Test/` — 回归测试
- `ThirdParty/` — 第三方库

### 文档
- [API 使用指南](API-Guide-CN.md)
- [当前版本已知 Bugs](../Issues/Remaining-Issues.md)
- [未完成工作与计划](../Plans/)

***

### 示例

可直接运行的示例位于 [`Example/`](../../Example/) 目录：

| 示例 | 说明 |
| --- | --- |
| `Example_Simple_Window` | 最基础的一个 Atom 窗口应用程序 |
| `Example_Simple_Window_Debug` | 带 Atom Debugger 调试覆盖层的最基础 Atom 应用程序 |
| `Example_Input_Demo` | InputSystem、动作绑定与鼠标输入 |
| `Example_UI_Runtime_Demo` | 使用 `UiTree` 的保留式 UI 与页面切换 |
| `Example_Physics_Demo` | 交互式 2D 物理 |
| `Example_ECS_Tour` | 实体、组件存取与查询 |
| `Example_Job_System_Tour` | 任务提交、依赖与等待 |
| `Example_Lua_Scripting` | 加载 Lua 脚本并控制音频播放 |
| `Example_MusicCard` | 基于 Atom 的音乐播放器 |
| `Example_Audio_Playback` | 音乐播放与淡入淡出 |
| `Example_SFX_Playback` | 使用 Voice Pool 重叠播放音效 |
| `Example_Audio_Metadata` | 使用 `AudioMetadataReader` 读取音频标签和属性 |
| `Example_Packaged_Music` | 从 APKG 读取 MP3/WAV 条目到内存并播放 |
| `Example_Homeless` | Atom Engine 产品， 一个持续开发中的像素风休闲游戏 |


***

### 编码规范

请参阅完整的[编码规范文档](CODING_STANDARD-CN.md)

***

## 资产打包工具

Atom Packager 允许开发测用户打包自己游戏资产成为资源包供游戏读取，目前支持目录树、资源类型和内容校验

详见：[打包工具文档](../../Engine/Atom/Resources/Utilities/Packager/Doc/Packager-CN.md)

***

## 引擎依赖

各依赖的用途、上游 Git URL 和锁定 commit 记录在 [`ThirdParty/README.md`](../../ThirdParty/README.md)

### 源码依赖

| 库 | 版本 | 路径 | 用途 |
| --- | --- | --- | --- |
| [SDL3](https://github.com/libsdl-org/SDL) | 3.4.12 | `ThirdParty/SDL3/` | 窗口、渲染、音频与输入 |
| [SDL_mixer](https://github.com/libsdl-org/SDL_mixer) | 3.2.4 | `ThirdParty/SDL_mixer/` | 混音，PCM 由 Atom 解码 |
| [ImGui](https://github.com/ocornut/imgui) | 1.92.9 | `ThirdParty/ImGUI/` | 调试覆盖层 UI |
| [Lua](https://www.lua.org/) | 5.4.7 | `ThirdParty/Lua/` | 脚本 |
| [TagLib](https://taglib.org/) | 2.1.1 | `ThirdParty/taglib/` | 音频元数据 |
| [utfcpp](https://github.com/nemtrif/utfcpp) | 4.0.8 | `ThirdParty/utfcpp/` | UTF-8 验证与转换 |
| [minimp3](https://github.com/lieff/minimp3) | `ea99364` | `ThirdParty/minimp3/` | MP3 解码 |
| [stb](https://github.com/nothings/stb) | `2c980bb` | `ThirdParty/stb/` | 图片解码 |
| [Yoga](https://github.com/facebook/yoga) | 3.2.1 | `ThirdParty/Yoga/` | Flexbox 布局 |
| [FreeType](https://github.com/freetype/freetype) | 2.13.3 | `ThirdParty/FreeType/` | 字体加载与字形栅格化 |
| [HarfBuzz](https://github.com/harfbuzz/harfbuzz) | 10.4.0 | `ThirdParty/HarfBuzz/` | OpenType 文本塑形 |
| [EnTT](https://github.com/skypjack/entt) | 4.0.0 | `ThirdParty/EnTT/` | 实体与组件存储 |

### 依赖编译

第三方依赖默认构建为静态库。首次干净构建耗时较长，后续构建会复用 CMake 和编译器产物。

***

## 未来规划

- [x] **SDL_GPU 支持** — 支持 D3D12、Vulkan 和 Metal 的着色器产物，基础 2D/3D 绘制
- [x] **Renderer2D 与 Debugger** — 精灵批绘制、字体图集、后处理和 ImGui 调试面板
- [x] **ECS 与 2D 世界** — EnTT 存储、场景加载、图块地图、2D 物理、相机、逐帧动画和粒子
- [x] **资源工具** — APKG 资产打包、检查和 VFS 挂载
- [x] **首个 Beta SDK** — 动态库安装和 CMake 导出、运行时资源部署
- [ ] **原生 Vulkan 后端与更完整的工具链**

***

##  致谢

由衷感谢以下开源项目及其贡献者。

- [SDL3](https://github.com/libsdl-org/SDL) 和 [SDL_mixer](https://github.com/libsdl-org/SDL_mixer)
- [ImGui](https://github.com/ocornut/imgui) 和 [Yoga](https://github.com/facebook/yoga)
- [FreeType](https://github.com/freetype/freetype) 和 [HarfBuzz](https://github.com/harfbuzz/harfbuzz)
- [Lua](https://www.lua.org/) 和 [EnTT](https://github.com/skypjack/entt)
- [TagLib](https://taglib.org/)、[utfcpp](https://github.com/nemtrif/utfcpp)、[minimp3](https://github.com/lieff/minimp3) 和 [stb](https://github.com/nothings/stb)

***

## 许可证
本项目使用 [MIT License](../../LICENSE)
