# Atom 未完成工作统一清单

> 状态：引擎问题、Release 准入与任务排期的统一入口（仅记录引擎侧内容，不含 Example / 产品侧问题）。
> 更新日期：2026-11-24

## 1. 使用规则

- `[ ]` 未开始
- `[-]` 处理中
- `[x]` 已完成（保留实施历史，不删除）
- `[!]` Beta 阶段暂缓

**记录边界**：本文件只跟踪引擎核心（模块、后端、契约、生命周期、构建、测试）的问题与规划。
`../../Example` 下的示例应用（如 MusicCard）的 bug 与产品侧内容不在此记录，发现后直接修复或在其自身
目录内维护。

**优先级定义**：

| 优先级 | 含义 | 触发条件 |
|---|---|---|
| P0 | 稳定性 / 确定性 / 崩溃 | 悬垂引用、未定义行为、数据竞争、崩溃 |
| P1 | 核心架构与生命周期 | 影响正确性、可维护性、模块边界的结构性问题 |
| P2 | 能力 / 功能 | 缺失的子系统、渲染 / 音频 / 输入等能力 |
| P3 | 工程化 / 产品化 | 测试基线、CI、SDK、许可证、工具链 |

---

## 2. P0：稳定性与确定性问题

### ARCH-004：引擎事件单次分发

- [x] `SDL3Window::PollEvent()` 只做原始事件 hook 与单次转换，`RenderWindow::ProcessEvents()` 负责唯一一次引擎分发。
- [x] 未映射的 SDL 事件不再以 `EventType::None` 发送给 Screen。
- [x] `SDL_EVENT_QUIT` 与 `SDL_EVENT_WINDOW_CLOSE_REQUESTED` 都转换为关闭事件。
- [x] 平台事件在 SDL3 后端转换为规范化 `IEvent`；普通业务与 ImGui 桥接层均不接收原始 SDL 指针。

### ARCH-105：ScreenManager 生命周期安全（裸指针悬垂）

**背景**：`ScreenManager` 用 `Screen*` 裸指针同时承担「所有权句柄」和「栈内引用」两种职责，
`LoadScreen` 会原地替换同名 Screen 并析构旧对象，但 `current_screen_` 与 `screen_stack_` 仍持有旧裸指针，
形成悬垂引用。

- [x] 将 `current_screen_` / `screen_stack_` 的裸指针改为 `ScreenId` + generation handle 或 `std::shared_ptr`（RAII）。
      已落地：注册表、`current_screen_`、`screen_stack_` 统一为 `std::shared_ptr<Screen>`；替换/卸载时先把每个句柄
      重定向到新对象（或移除），再释放旧对象，因此不存在「旧对象已析构、句柄仍指向它」的窗口。
      容器的修改一律发生在生命周期回调之前，回调之后不再使用任何容器迭代器——`OnDeactivate()` 里重入
      `LoadScreen`/`UnloadScreen` 会让注册表 rehash，这正是旧实现悬垂的另一条路径。
- [x] `LoadScreen` 替换同名 Screen 时，若该 Screen 是 current 或在栈上，必须先明确处理（拒绝、出栈或安全替换），禁止静默析构后留下悬垂指针。
      已落地：默认 `ScreenReplacePolicy::Reject` 返回 `NameConflict` 且不触碰既有注册；显式 `Replace` 时先重定向栈槽，
      对 active 先 `OnDeactivate()` 再激活新对象，保证激活/去激活配平。
- [x] `SwitchScreen` / `PushScreen` / `PopScreen` / `LoadScreen` 返回明确结果（成功 / 未注册 / 同名冲突 / 空指针）。
      已落地：统一 `ScreenOpResult`（`Success` / `NotFound` / `NullScreen` / `InvalidName` / `NameConflict` /
      `Unregistered` / `InUse` / `EmptyStack` / `AlreadyVisible`）+ `ToString()`；重复切换/压入当前 Screen 为
      `AlreadyVisible`，栈空弹出为 `EmptyStack`。
- [x] 禁止静默覆盖 active/stack 中的同名 Screen。已落地：新增 `UnloadScreen()`，active 时返回 `InUse`，
      其余情况连同引用它的栈槽一起移除；不变式「每个存活句柄都指向已注册 Screen」由替换/卸载的重定向保证，
      `GetScreenName()` 因此只依赖注册表，不需要兜底分支。
- [x] 回归：`Atom_Window.ScreenManager`（替换 active/栈上 Screen 后无悬垂、旧对象立即析构、卸载/出栈结果可判定，
      以及 `OnDeactivate` 回调内重入注册表时的安全）。
- 验收：替换、卸载或出栈 Screen 后不存在悬空引用，且所有操作结果可判定。

### ARCH-005：Lua 错误处理与空指针保护

- [x] 检查 `lua_tostring()` 返回空指针的情况，完整记录错误字符串。
      已落地：`LuaHost::HandleError` 对非字符串错误对象改用**受保护**的 `luaL_tolstring` 渲染（table / nil /
      userdata 都能得到可读文本，抛错的 `__tostring` 也只产生一次渲染失败而不会 longjmp 出 C 栈）；
      日志同时带 Lua 状态码名称与错误正文。
- [x] 为 Lua 调用增加 stack guard，保证失败后栈平衡。
      已落地：新增 `Lua/LuaGuard.hpp` 的 `LuaStackGuard`（RAII 恢复 `lua_gettop`）；`LoadScriptSource` /
      `ReloadScript` / `CallLuaFunction` 全部在 guard 下运行，`ReloadScript` 的 `package.loaded` 操作额外判表
      （沙箱环境没有 `package` 时不再对 nil 取域）。
- [x] Music/SFX/Mixer/Transition 注入对象为空或失效时返回受控 Lua 错误。
      已落地：`ContextBridge.hpp` 新增 `RequireLuaContext()`，缺少注入上下文或子系统指针为空时统一走
      `luaL_error`；`LuaMusic`/`LuaSFX`/`LuaVolume` 不再解引用空指针。
- [x] 附带修复：只有真正执行成功的脚本才记入 `loaded_scripts_`；`Initialize()` 重复调用不再泄漏第二个 `lua_State`；
      `luaL_tolstring` 返回空指针时 `Lua.Log.*` 仍保持栈平衡。
- [x] 回归：`Atom_Lua.LuaHost`（语法错误 / 运行时错误 / table / nil / 抛错 `__tostring` / 空注入 / 缺上下文 /
      VFS 重载，逐项断言栈平衡）。
- 验收：语法错误、运行时错误、非字符串错误对象和空注入均不崩溃。

### ARCH-006：公共数值参数缺少统一边界契约

- [x] `SetFPS(0)` 明确表示不做软件限帧，计时器不会除零；重新初始化窗口会恢复门面层保存的 FPS 设置。
- [x] 校验圆形半径、音频 offset、voice 上限和潜在大内存参数。
      已落地：新增 `Backend/Contracts/Numeric/NumericContract.hpp` 作为唯一契约来源。`Renderer2D::DrawCircle`
      校验半径与圆心（NaN/Inf 不再产生 NaN 顶点）、`CreateTexture` 用 `IsValidTextureSize` 拒绝溢出与超过 16384
      的尺寸、后处理 `corner_radius`/`feather` 走同一半径契约；`MusicPlayer::Seek` 与全部 SDL3
      `IAudioSource::SetPlayingOffset` 拒绝非有限 offset；`MusicPlayer::LoadFromMemory` 拒绝空/零长缓冲区；
      `VoicePool` 构造钳制 voice 数，`SetVoiceLimit`/`SFXPlayer::SetVoiceLimit` 显式拒绝越界值；
      `DecodeImageMemory` 先用 `stbi_info_from_memory` 预读头部，在 stb 真正分配之前按**解码后总字节数**
      （`max_decoded_image_bytes`，默认 256 MiB）拒绝超限尺寸；这是总量预算而不是单轴上限，因此 1×20000 的
      细长条仍可解码，而 16384×16384（约 1 GiB）会被拒绝（stb 对 BMP/TGA/PSD 等格式只按 int32 乘积设上界，
      20000×20000 仍会被放行并分配约 1.2 GB）。
- [x] 统一音量范围和非法参数处理方式。
      已落地：0–100 统一由 `numeric::SanitizeVolume` 处理——非有限值收敛为静音，越界钳制；`AudioMixer` /
      `MusicPlayer` / `SFXPlayer` / `VoicePool` 与全部 SDL3 `IAudioSource` 实现共用同一函数，不再各自 `std::clamp`
      （`std::clamp(NaN)` 会原样返回 NaN）。`MusicCrossfade` 的淡入淡出时长同样拒绝 NaN/Inf。
- [x] 回归：`Atom_Backend_Contracts.NumericContract`、`Atom_Media.AudioMixer` / `Atom_Media.VoicePool` /
      `Atom_Media.MusicCrossfade` / `Atom_Media.Image.ImageDecoder`。
- 验收：非法输入不会造成崩溃、除零、溢出或异常大分配。

### ARCH-110：日志并发与实时路径

- [x] 日志级别使用原子或同步访问。已落地：`view_log_level_` 改为 `std::atomic<LogLevel>`（relaxed 读），
      新增 `GetViewLogLevel()`，读取不再需要 logger 锁。
- [x] 使用线程安全时间格式化，Channel 避免无意义复制。
      已落地：时间戳改用 `localtime_s` / `localtime_r` + `snprintf`（原 `std::localtime` 返回共享静态缓冲区，
      多线程同时写日志会互相破坏，现额外记录毫秒便于排查并发顺序）；listener 列表以 `shared_ptr<const Listener>`
      保存，`LogOut` 只做引用计数拷贝而不是逐个复制 `std::function`；`LogOut` 的消息参数按值移动，
      通道名/文件/函数名用 `assign()` 一次成形。
- [x] 音频实时路径不得同步写控制台或持有阻塞锁。
      已落地：控制台输出交给专用 writer 线程 + 有界队列（默认 4096 行；满时丢最旧行，队列长度为 0 表示拒绝
      一切，丢弃数计入 `GetDroppedConsoleLineCount()`）。上限计的是**全部待写行**（已排队 + writer 已取走
      正在写的那一行），因此 `GetPendingConsoleLineCount() <= 上限` 恒成立；调低上限同样会裁剪已排队行
      并计入丢弃数。`LogOut` 只在锁内做「快照 listener + 写 ringbuffer」，
      不做任何 I/O，decoder/音频线程不会阻塞在控制台上；`GetPendingConsoleLineCount()` 可观察在途行数，
      `FlushConsole()` 等待「队列空 **且** 在途写完」，供工具与退出路径排空。
- [x] 后续提供 sink、异步队列和 Release 日志裁剪。异步控制台队列与文件落盘 sink 均已落地：
      控制台与文件各有一条有界队列 + 专属 writer 线程；文件 sink 只有一个开关
      `SetFileOutput(bool)` —— 开启后自动创建运行目录下的 `Log/<YYYYMMDD-HHMMSS>.log`
      （每次运行一个新文件，同一秒内重启用 `-N` 后缀避免覆盖上一次运行的日志；
      该文件与控制台共用 `SetViewLogLevel` 阈值），关闭时先把待写队列落盘再关闭文件。
      剩余的只有 Release 编译期日志裁剪，以及按大小/天数的轮转与保留策略。
- [x] **启动日志丢失（2026-09-25 发现）**：`Log::LogOut` 原来只实时派发给已订阅 listener、不保存历史，
      而 `LogDebugger` 在 `RenderWindow` 创建后才 `Subscribe`，导致资源准备/加载阶段日志在订阅前已被丢弃。
      已落地 **轻量 ringbuffer** 方案：`Log` 单例维护最近 N 条 `LogRecord`（默认 512），`LogOut` 实时派发的同时写
      ringbuffer，`Subscribe` 在锁外按顺序回放给新订阅者（回调内可再次打日志或退订）；
      `SetRecentCapacity()` / `GetRecentRecords()` / `ClearRecentRecords()` 可调可控，置 0 关闭缓冲。
      **文件写入 sink** 已落地（单开关 `SetFileOutput`），见上一条。

### ARCH-117：Renderer2D 纹理句柄在 Shutdown 后悬垂（新增，2026-10-01）

**背景**：`Renderer2D::Shutdown()` 会 `textures_.clear()` 销毁它持有的全部 `Texture` 对象，但
`TextureCache` 发出的 `TextureHandle` 允许比它活得更久（Screen、资源包、缓存都不必在 renderer
拆解前先释放句柄）。此时 `GpuTextureRecord::~GpuTextureRecord()` 仍调用
`renderer->EnqueueDeferredTextureDestroy(texture)`，而后者第一件事就是读 `texture->owner_`
——对已释放内存的解引用（UB）。MusicCard 示例退出时稳定复现 0xC0000005：
`Renderer2D::Shutdown()` 释放 140 个纹理后，紧接着的 `artwork_textures_` / `background_texture_`
析构就在该路径上崩溃（GDB 下因堆布局不同可能不崩，属典型堆布局相关 UB）。

- [x] `Renderer2D` 新增 `TexturePoolState`（共享存活标志）：`Shutdown()` 先置 `alive = false`
      再销毁纹理对象，`Initialize()` 安装全新 state，因此旧世代句柄永远无法回收新世代纹理。
- [x] `GpuTextureRecord` 持有该 state 的 `shared_ptr`，析构时先判 `IsPoolAlive()` 再触碰
      `texture`/`renderer`；`TextureHandle::IsValid()/Get()` 同样先判存活，Shutdown 后
      句柄自动变为「无效且 `Get() == nullptr`」，不再交出悬垂指针。
- [x] 回归：`Atom_Render_Resources.TextureCache` 用 stub `IRenderDevice`/`IRender2DContext`
      覆盖三种顺序（Shutdown 后释放句柄、renderer 先析构、重新 `Initialize()` 后旧句柄仍失效）；
      把判据还原成修复前的写法该用例会失败。
- 约束：句柄的可见性（`IsValid` / `Get`）必须始终以池存活为准，任何绕过它直接暴露
  `Renderer2D::Texture*` 的新 API 都会重新引入同一类悬垂。

---

## 3. P1：核心架构与生命周期

### ARCH-101：可选的运行时组合层

- [x] `Runtime/Application` 已成为唯一帧循环拥有者：初始化 `RenderWindow` 与 `TimeSystem`，固定执行
      Tick → 输入/事件 → FixedUpdate × N → Update → Render → Overlay → Present，并负责 screen/GPU 资源
      在 backend 销毁前释放。`RenderWindow` 已收窄到平台窗口、事件泵、交换链与帧提交。
- [x] `Screen` / `ScreenManager` 已移入 `Runtime/`；Screen 负责菜单、暂停、加载等呈现导航，而非可序列化游戏世界。
- [x] Window 的旧 listener registry 已迁入 Runtime observer registry，仅供 Debugger/Overlay 等工具集成；游戏系统由
      Runtime 显式调度，不以匿名窗口回调作为核心执行模型。
- [-] `GameWorld` 第一阶段已落地：它拥有一个 `EntityWorld`、固定的 Input → FixedUpdate → Update → LateUpdate
      阶段、注册顺序稳定的系统调度、阶段边界实体命令缓冲和 FIFO 游戏事件队列。系统仍须遵守「结构修改仅经命令缓冲」
      的约定；Scene/Prefab、游戏组件与具体系统尚未接入。回归：`Atom_Runtime.GameWorld`。
- [ ] 后续建立 Scene/Prefab；大世界应由 `WorldSession` + 可流送 `WorldChunk` 承载，不能把整个游戏世界折叠为一个
      Screen。
- 约束：不得破坏用户独立组合 Music、SFX、Mixer 和 Transition 的能力；不在 Runtime 引入强制 `AudioSystem`。

### ARCH-107：统一资源系统与 VFS

- [x] `Atom_FS` 第一阶段完成：`AssetPath`、只读 `IFile`（含 `Tell`/`Seek`/`ReadNext` 顺序游标）、`IFileSystem`、`NativeFileSystem`、`MemoryFileSystem`、`OverlayFileSystem`、`Vfs` 挂载表、`PackageFileSystem`（APKG v2 只读挂载，`List` 使用目录表）。完整设计见 `../Plans/Specs/Subsystem-Plans-CN.md`；CTest：`Atom_FS.AssetPath` / `NativeFileSystem` / `MemoryFileSystem` / `OverlayVfs` / `VfsMount`。APKG 往返和损坏包测试见 `Atom_Packager.PackageBuilder`。
- [x] `Atom_Assets` 资源层（阶段 B）：`AssetKind`、`ResourceId`（path+kind+variant）、`ResourceHandle<T>`、`IResourceLoader`/`TypedResourceLoader`、`ResourceManager` 去重缓存与 `SetRecycleCallback`（最后句柄释放时回调，供 C1 帧边界回收）。CTest：`Atom_Assets.ResourceManager`。
- [x] 阶段 C2 Script：`LuaLoader::LoadScript/ReloadScript(IFileSystem, AssetPath)` 走 `IFile` + `luaL_loadbuffer`；`LoadScriptSource` 支持执行已缓存源码；`ScriptSourceLoader` 产出可共享的 `std::string` 资源。旧裸磁盘路径 API 已移除。
- [x] 阶段 C1 Texture：`DecodedImageLoader` + `LoadTextureFileSystem` + `TextureCache`/`TextureHandle`；GPU 销毁走 `Renderer2D::EnqueueDeferredTextureDestroy` + `FlushDeferredTextureDestroys`（帧外）。
- [x] 阶段 C3 Audio：解码器从路径改为 `IFile` 流。`IAudioDecoder` 新增 `OpenStream(IFile&)` 纯虚并删除旧 `Open(path)`；`RiffWaveReader`/`WavProfDecoder`/`Minimp3Decoder`（回调 IO）/`SDL3WavDecoder`（全量读回退）各自实现；`AudioClipLoader` 新增 `Load(IFileSystem, AssetPath)` 与 `OpenStreaming(IFileSystem, AssetPath)` 入口，`StreamingResult` 持有 `IFile` 所有权保证流式解码器生命周期。同时确立「string 便捷层 + VFS 核心层」双轨：各加载器另提供 `Load(id, "res://...")` 便捷重载，内部 `AssetPath::TryParse` 后经 `Vfs::GetInstance()` 全局单例落地。
- [x] 阶段 D 验收：目录与 APKG 同一 URI 加载 Texture + Script + Audio 并断言共享。`AudioClipResourceLoader`（kind=Audio）让音频与 Script/Texture 一样走 `ResourceManager`；`MusicPlayer` 新增 `Load(IFileSystem, AssetPath)` 且 `Track` 持有 `IFile`。CTest：`Atom_Assets.StageDAcceptance`。
- [x] APKG v2 读取和写入已合入当前树。格式契约为 `../../Engine/Resources/Filesystem/PackageFormat.hpp`，
  支持目录表、资源分类和跨 chunk 读取，当前只写 store。CLI 为 `packager_tool pack <input> <output.apkg> [package_path]`。
  v1 已退役。GUI 及文件系统重构见 [Packager 重构](Plans/Specs/Packager-Refactor-CN.md)。
- [x] VFS 挂载表读写有快照同步。包替换后拒绝用旧清单打开新包内容，并提供显式内容校验。
- [ ] 定义跨后端的文件与目录遮蔽、帧级热重载切换，以及原生路径在外部并发更换链接时的句柄级隔离。
- [ ] 后续增加异步加载、热重载、依赖图和内存预算（依赖 Job System）。
- 验收：Texture、AudioClip、Script 可通过统一 URI 加载并共享资源（已通过 `Atom_Assets.StageDAcceptance` 验证）。
- 实施阶段划分（A/B/C/D）、待决问题与当前进度见 `../Plans/Specs/Subsystem-Plans-CN.md`。

### ARCH-108：Entity 职责拆分（ECS 前置）

- [x] 实体/组件存储落地（`ECS/`）：`Entity`（32 位索引 + 32 位世代句柄）、`EntityWorld`（生命周期、类型化组件读写、`ForEach`/`With` 遍历）、`ECS/Components.hpp` 组件词表。
- [x] 组件数据不持有或加载任何渲染后端资源：组件是纯数据，无虚函数、无行为、不反向持有 world。
- [x] 后端存储不进入任何公开头文件：`Atom_3rd_EnTT` 以 `PRIVATE` 链接，全仓公开头零 `entt::` 引用（已用脚本核验）。换后端只需改 `ECS/EntityWorld.cpp` 加组件清单。
- [x] 句柄使用 ID + generation，不暴露裸指针：跨槽位回收时世代 +1，旧句柄经 `IsAlive`/`CheckAlive` 判定失效，所有可失败操作返回 `atom::Error` 而不是崩或静默改数据。
- 决策：**引入 EnTT v4.0.0 作为后端**（原计划写的是「不直接引入复杂 archetype ECS」）。理由：后续物理是「每物体挂一堆组件、系统遍历」的形态，要的正是可扩展的开箱实现；而 EnTT 的 `registry`/`view`/稀疏集语义足够简单，不构成 archetype 复杂度。代价与约束记录在 `ECS/README.md`：不使用其自带 CMake（3.28 下限、sanitizer 参数外泄、目标名不符合 `Atom_3rd_*` 约定），并因其实测在 `-DNDEBUG` 下会静默损坏状态，门面必须自行预校验。
- 关联：`Physics/README.md` 已预留 ECS 职责边界（ECS 持有 entity/component 存储，Physics 持有操作其物理组件的 system）。
- 未做：行为系统尚未接入（无系统消费 `EntityWorld`）；类型擦除遍历、事件/调度器、序列化、多线程均未实现。可运行示例见 `../../Example/ECS/EntityWorldTour.cpp`。
- [ ] **ECS 遍历顺序契约（后续处理）**：`ForEach` 的公开注释曾称按 entity index 升序，而实现实际使用稳定的 backend pool order；`With` 才排序为 index 升序。先决定是否以稳定 pool order 作为正式确定性约定，再统一 `EntityWorld.hpp` / `ECS/README.md` 并添加契约测试；本轮 Runtime 拆分不改热路径实现。
- CI 未验证：MSVC 与 Linux GCC 编译（本地仅 MinGW GCC 15.2 验证），需 CI 跑过一次才算验收。

### ARCH-109：Lua 对象生命周期与隔离

- [x] `LuaContext` 已替代命名空间全局裸指针（g_music/g_sfx/g_mixer/g_transition/g_filesystem 已移除，改为单一注入结构体，空指针表示「子系统未挂载」）。
- [x] Entity 绑定使用 ID + generation，避免暴露裸指针。（已落地：`atom::ecs::Entity` 即 32 位索引 + 32 位世代，后端句柄不出现在公开 API 中。Lua 侧绑定尚未开始。）
- [ ] 保证重复 Initialize、Shutdown 和热重载安全。
- [ ] 后续增加内存限制和可选标准库沙箱。

### ARCH-112：扩展回调由单槽改为 Listener Registry

- [x] Event、Update、Overlay、Shutdown 使用 token/RAII Connection 注册。（Runtime 拥有 observer registry；`RenderWindow` 不再承担游戏/工具调度。）
- [x] Debugger、Profiler、Console 和用户 Overlay 可以并存。（共享 ImGui context 已落地，见 ARCH-113。）
- [x] 注销一个监听器不得清空其他监听器。（已落地：按 id 独立注销。）
- 约束：监听器不得在自身被分发期间注销。

### ARCH-113：多个 ImGui Overlay 需要共享上下文

- [x] 由窗口级 `OverlayManager` 共享一份 ImGui 上下文；Debugger/Panels/LogDebugger/未来的 Profiler/Console 只贡献 panel 内容。
- [x] 旧 SDL_Renderer ImGui 适配器已退出 Atom target，SDL_GPU 的 `imgui_impl_sdlgpu3` 已注册并通过单 Debugger 验收。
- [x] `Log` 提供线程安全的 RAII subscription；`LogDebugger` 是 `DebugPanel` 子类，与自定义面板平级 `Attach`，不再经由 `SetLoggerEnabled` 托管。
- [x] 可见性 `SetEnabled` 与生命周期 `Attach/Detach` 分离；调试面板默认槽位由 `Debugger/PanelLayout` 写入，ImGui `IniFilename=nullptr`，不再依赖 imgui.ini。
- [x] 目录：`Debugger/`（DebugPanel、LogDebugger、FontLoader、PanelLayout、Overlay）；`Window/` 仅保留窗口/Screen/OverlayManager。
- [x] `NewFrame()` / `Render()` 必须成对出现在 **Overlay 阶段**（即设备 `BeginFrame()` 成功之后），
      不能把 `NewFrame()` 放在 Update observer：`BeginFrame()` 失败（最小化时 swapchain 纹理为空、swapchain 重建、
      resize）时 Runtime 会跳过整个 Overlay 阶段，留在 Update 阶段的半开帧会让下一帧命中
      `imgui.cpp` 的 "Forgot to call Render() or EndFrame()" 断言，并让退出路径在销毁未收尾的上下文时 abort。
      `OverlayManager` 现在在同一回调内先 `NewFrame()`、再画 panel、最后 `Render()`；最小化/还原回归通过。
- 验收：同一窗口可挂多个 ImGui Overlay 而不互相覆盖。

### ARCH-114：Packager 路径与编码加固

- [x] CLI argv 在 Windows 读取宽字符，路径使用 `PathFromUtf8` / `PathToUtf8`。
- [x] 交互式 TUI 的 Windows 控制台使用宽字符输入。重定向输入采用 UTF-8。

### ARCH-115：ImGui 原生 Multi-Viewport

- [ ] 启用 `ImGuiConfigFlags_ViewportsEnable`，并补齐 SDL3 platform backend 的 viewport 创建、销毁、移动和输入路由。
- [ ] 为 SDL_GPU renderer backend 实现每个 viewport 的 swapchain/render target 和 draw-data 提交。
- [ ] 在主帧之外调用 platform window update/render 生命周期，并验证资源同步、resize、DPI 和 shutdown。
- 说明：ARCH-113 解决同一主窗口内的多个 ImGui window；ARCH-115 解决可拖出为原生 SDL 窗口。

### ARCH-116：Backend Registry 与 Runtime 职责收敛（新增，2026-09-29）

**背景**：plugable backend 架构目前存在职责重叠——`RenderBackendRegistry`（工厂注册表）与
`RenderBackendRuntime`（内置后端注册入口）分工尚可，但 `BackendRuntime`（音频）同时承担了
「注册表 + 活动后端 + generation + listener」四重职责，与渲染侧「Registry / Runtime 分离」的
对称性不一致。

- [ ] 明确音频侧 Registry（工厂/解码器注册）与 Runtime（活动后端、generation、listener）的边界，与渲染侧对称。
- [ ] 统一「上层只消费 Contract + Registry，Runtime 是唯一认识具体后端的层」这一规则，写进 CODING_STANDARD。
- [ ] 后端切换协议（先建后换 + Quiesce + 原子替换 + generation）是否适用于渲染后端，需在 RENDER-006 前给出结论。

### ARCH-118：MusicPlayer 轨道生命周期（新增，2026-10-01）

**背景**：`Load()` 只为「已加载」这一侧建模，缺少对应的释放口：`tracks_` 只增不减，一旦加载，
decoder、打开的文件句柄和流式 source 的缓冲就常驻到 `Reset()` 或析构。遍历曲库的播放器
（MusicCard 示例）会因此线性增长——实测 154 首后工作集 1051 MB 且持续上升。放大倍率的另一半在
后端：`SDL3StreamingMusicSource` 在构造函数里**无条件** `resize(4 MiB)` 环形缓冲，而预取相邻曲目
创建的 source 往往从不播放，等于每首白扣 4 MiB。

同时 `MusicPlayer::Track` 的成员顺序（`source`、`duration`、`file`）与它自己的注释相反：
析构顺序是 `file` 先亡、`source` 后亡，而流式解码器正是从该 `file` 读取（WavProf 按需读 64 KiB 窗口），
属于 ARCH-117 同族的悬垂风险。

- [x] 新增 `MusicPlayer::Unload(id)`：停止并销毁单条轨道，立即释放 decoder、流式缓冲与文件，
      同步清理 `current_playing_id_`；返回是否确有该 id。这是 `Load()` 的释放半边。
- [x] `Track` 把 `file` 声明在 `source` 之前，使 `source` 先析构、`file` 后析构，与注释一致；
      `Load` / `LoadFromMemory` 的构造点同步改写，顺序在代码里可见。
- [x] `SDL3StreamingMusicSource` 的环形缓冲改为首次播放时惰性分配（`EnsureRingBuffer()`，
      失败时 `Play()`/`SetPlayingOffset()` 报告失败而不是启动一个没有缓冲的解码线程）；
      `ReleaseBackendHandles()` 释放缓冲，不再把 4 MiB 钉到 source 析构。
- [x] 回归：`Atom_Media.MusicPlayer` 断言 Load/Unload 往返（源计数回到 0、重复 Unload 为
      no-op、卸载正在播放的轨道会清空 now-playing、`Reset()` 释放全部）。
- [ ] 仍待做：`MusicPlayer` 的 `mutex_` 覆盖了整个解码器打开过程（含磁盘 IO），渲染线程调用
      `Play`/`Stop`/`Unload` 时会被一次慢打开阻塞；后续应把慢操作移出锁外，或引入异步加载。
- 约束：轨道级释放必须由调用方（播放器策略）决定驻留窗口，引擎不擅自丢弃 `Load` 过的轨道。

---

## 4. P2：子系统与能力

### 4.1 调度与输入

### CORE-001：固定时间步与调度

> 状态说明：Time 模块已接入主循环，本节前两项已完成；剩余为音频/渲染对齐等后续调度。

- [x] 将逻辑更新与渲染帧率解耦，支持 accumulator、最大追帧次数和插值。（`Time/` 分域时钟 + 固定步 accumulator + max catch-up + alpha；见 `../Plans/Specs/Subsystem-Plans-CN.md`）
- [x] 明确 Event → Fixed Update → Variable Update → Render → Present 顺序。（`Runtime::Application::Run` 已落地）
- [ ] 接入细节：physics domain（120Hz）已创建但未被 `Application::Run()` 消费；alpha 插值系数尚无消费方（依赖精灵/变换状态，归 ECS/渲染范畴）。
- [ ] P3 音频设备钟 `SyncTo`、卡点与 A/V 对齐（设计见 `../Plans/Specs/Subsystem-Plans-CN.md`）。
- [ ] P4 渲染插值与统一 shader time（同上）。

### CORE-002：InputSystem

- [x] 建立按帧维护的按下、持续、释放状态。（2026-10-15：`Input/InputSystem` 落地，单例 + BeginFrame/ProcessEvent + 键/鼠标三态 + chord/action 查询，含单测）
- [x] 支持动作映射，避免业务代码直接依赖 SDL keycode。（`Input/ActionMap` 由 `Event/` 迁入，`atom::input` 命名空间）
- [x] 接入 `Runtime::Application::Run()`：在事件轮询前调用一次 `InputSystem::BeginFrame()`，每个规范化事件先经
      `InputSystem::ProcessEvent()` 再分发给 Runtime observer 与 Screen，因此 `HandleEvent` 内读到的就是当前事件的状态。
      由此**业务代码不得再自行调用 `BeginFrame()`**（同一帧调用两次会把真实的按下边沿提前结算成 Held）。
- [x] 修复首版三处缺陷（2026-10-15 复查）：未映射 scancode 译成 `Key::Unknown`（值为 0）会被写进 `keys_[0]`，
      污染真实按键，现已显式丢弃；窗口失焦后 SDL 不再发 key-up，按住的方向键会永久卡在 Held，现由
      `EventType::FocusChanged` 分支调用 `Reset()` 释放；`Reset()` 不再清空鼠标坐标（失焦时鼠标有真实位置，
      清零会让重新聚焦后的首次移动算出虚构的 delta），丢弃基线改为显式调用 `ResetMousePosition()`。
      回归用例已覆盖这三种情形。
- [ ] 多设备合并（键盘 + 手柄）与手柄支持。
- [x] UI 抢输入契约（2026-10-15 落地，2026-10-15 修正方向）：游戏内 UI（聊天框、菜单）与调试层都会吃键盘，
      引擎原先没有任何口径，导致「拖着调试面板动、方块跟着跑」和「聊天框打字时角色还在走」两类问题。
      现提供**与 UI 框架无关**的 `InputSystem::SetUiCapture(mouse, keyboard, text_input, source)` 与三个查询：
      `IsMouseCapturedByUi()` 挡鼠标类输入、`IsKeyboardCapturedByUi()` 挡一次性命令、`IsTextInputCapturedByUi()`
      挡持续输入（按住移动）。**状态机不做屏蔽**，始终如实报告物理设备状态，是否让位由业务决定。
      调试覆盖层是这套契约的一个消费者（`OverlayManager` 每帧只上报鼠标捕获，来源名 `ImGui debug overlay`）；
      `IDebugImGuiBackend` 因此只保留 `WantsMouse()`，不再暴露 `WantCaptureKeyboard`/`WantTextInput`——调试层
      不应该参与定义游戏的输入语义，Release 构建里它根本不存在。
      已知代价：调试覆盖层在 overlay 回调里上报，对「刚开始拖拽的那一帧」晚一帧；游戏 UI 在自己的 Update 里上报，无此延迟。
- [ ] 捕获来源目前是**单槽**（后写覆盖）。当前只有游戏 UI 与调试层两个来源且职责不重叠，够用；等出现第三个
      会同时抢键盘的 UI 层（如背包 + 聊天）时，需要改成按来源聚合或引用计数。
- [ ] ImGui 文本输入与游戏按键的进一步协同：目前只提供「键盘/文本是否被 UI 捕获」的布尔判定，尚未提供
      「这次按键已被文本框消费、不要进 ActionMap」的逐事件口径，需要时再补。
- 现状：`Input/Key.hpp`（Key/MouseButton/KeyModifiers）、`Input/ActionMap.hpp`（键位到 Action）与
      `Input/InputSystem`（按帧状态 + UI 捕获）已就绪，主循环已接线；`../../Example/Input/InputDemo.cpp` 是可运行验收
  样例（按住移动 / 拖拽 / 动作边沿 / chord / 游戏内聊天框抢输入，外加实时状态面板）。多设备与手柄待做。
  两种读输入方式（事件 vs 轮询）的分工写在 `Input/InputSystem.hpp` 文件头与 [API 使用指南](../Community/API-Guide-CN.md#输入)
      的「输入」一节，每个 `Example` 里使用输入的位置也标了 INPUT 注释。

### CORE-004：统一错误模型

**背景**：引擎此前有 7 个互不相关的错误枚举（`fs::Result`/`PathError`/`AssetResult`/`ResourceIdError`/
`DecoderOpenStatus`/`PackageBuilder::Result`/`ScreenOpResult`）、213 处 `bool` 返回、142 处
`LOG_ERROR` 字符串拼接，四套失败信号机制（bool / 枚举 / void+日志 / 异常）同时存在，且跨模块翻译层
只有一处 `MapFsResult`。更严重的是**失败信息在中间层被丢弃**：调用方只能拿到 `bool` 或 `nullptr`，
拿不到原因。

- [x] 建立 `Error/` 基础层（2026-10-15 落地）：`atom::Error`（`ErrorCode` + `Module` + `operation` +
      `resource` + `detail` + `Message()`）、`atom::Result<T> = std::expected<T, Error>`、`Ok()`/`Fail()`、
      `ModuleName()`/`ErrorCodeName()`。错误码按模块分块（每模块 256 个：fs `0x01xx`、asset `0x02xx`、
      render `0x03xx`、audio `0x04xx` …），**只追加不改号**。平台错误状态在失败点捕获
      （`CaptureSdlError()` 读后即清、`CaptureLastSystemError()` 走 `FormatMessageW`、
      `CaptureErrnoMessage()`），因为 `SDL_GetError`/`GetLastError`/`errno` 都是会被下一次调用覆盖的单槽。
      该模块是**叶子模块**：不依赖 Log，也不依赖任何引擎模块，`Error` 只作为值传递、不自己写日志。
- [x] 迁移 Filesystem：`AssetPath::TryParse(value, out, PathError*)` → `AssetPath::Parse(value) -> Result<AssetPath>`，
      `TryParse` 保留为转发 `Parse` 的便捷包装；`fs::ToError(Result, operation, resource)` 提供唯一翻译入口。
      `IFile`/`IFileSystem` 的签名**不动**：`ReadAt` 是热路径，返回小整数枚举即可，由上层转换一次，
      不必让字符串穿过读路径。
- [x] 迁移 Asset：`IResourceLoader::Load`/`LoadTyped` 由 `AssetResult` 改为 `Result<void>`，loader 直接
      返回底层原因（例如 VFS 的 `FsNotFound`）；`ResourceId::Create` 取代带出参的 `TryCreate`；
      `ResourceManager::RegisterLoader` 改为 `Result<void>`；`MapFsResult` 保留。
- [x] **修复静默失败（本次重点）**：
      `RenderWindow::Initialize` 由 `void` 改为 `[[nodiscard]] Result<void>`——原先后端未注册或初始化失败
      只写一行日志然后 `return`，调用方完全无法察觉，直到 `Run()` 抛出 `std::runtime_error`；
      10 个 example/tool 调用点已改为检查返回值并报错退出。
      `ResourceManager` 新增 `TryAcquire<T>() -> Result<ResourceHandle<T>>`：`Acquire<T>` 只能返回空句柄，
      而 `AcquireRecord` 原先把 `AssetResult` 直接丢弃，加载失败与"缓存为空"无法区分；现在失败在
      `AcquireRecord` 内**只记录一次**（带 operation 与 resource path），`TryAcquire` 把完整 `Error` 交给调用方。
- [x] 回归：新增 `Atom_Error.Error`（消息渲染、注解不覆盖下层上下文、模块归属、平台错误读取并清除）；
      `Atom_FS.AssetPath` 断言每一种非法输入对应的错误码与 `PathError` 细节；
      `Atom_Assets.ResourceManager` 断言 `TryAcquire` 能区分 `AssetNoLoader`/`FsNotFound`/`AssetTypeMismatch`
      并保留最内层 operation。
- [x] 附带：Log 新增 `atom::log::asset::Resource` 频道（`Atom.Asset.Resource`），资源加载失败不再借用
      `core::Screen` 频道。
- [x] `AudioClipLoader` 不再丢原因（2026-10-15，审计记录）：四个入口原为 `std::optional`，把四种完全不同的
      情况（扩展名没有注册解码器 / 所有候选解码器都拒绝 / 解码成功但产出空 PCM / 文件根本不存在）压成同一个
      `nullopt`，调用方无法区分"损坏"与"缺失"，`AudioClipResourceLoader` 只好自己编一个通用的
      `AudioDecoderOpenFailed`。现改为 `Result<DecodedAudio>` / `Result<StreamingResult>`：
      VFS 打不开时透传 `fs::ToError`（`FsNotFound`/`FsNotFile`/`FsOutsideRoot`/`FsIoError`），
      `pcm.empty()` 报 `AudioDecodeFailed` 并附 detail，解码器解析失败报 `AudioDecoderOpenFailed`，
      非法 URI 直接透传 `AssetPath::Parse` 的路径错误码；`AudioClipResourceLoader` 与 `MusicPlayer`
      现在转发原始 `Error` 而不是再包一层。逐候选解码器的拒绝理由仍留在日志里（那是排查细节），
      `Error` 只承载身份与类别。回归：`Atom_Assets.ConsumerLoader` 断言缺文件 → `FsNotFound`、
      被拒 → `AudioDecoderOpenFailed`、坏 URI → `FsMissingMount`，且错误带资源路径与正确模块。
- [ ] 后续阶段（按需推进，不是当前阻塞项，逐项都确认过当前代码状态）：
      1. **Backend Contracts 与 Render 的 `bool` 虚函数**（25 处：`IWindow::Initialize`、`IRenderBackend::Initialize`、
         `IRenderDevice::BeginFrame`/`SetVSync`、`IRender2DContext` 4 处、`ITexture` 2 处…）——
         **RHI 已冻结**，必须与 RENDER-009 合并进行，否则同一批签名改两遍；现在不做。
      2. **Audio/Decoder 契约**：`DecoderOpenStatus` 枚举仍在；`IAudioSource::SetPlayingOffset`、
         `IAudioDecoder::Rewind`/`SeekToFrame` 仍返 `bool`。按需迁移，不专门排期。
      3. **`LuaHost`**：`Initialize`/`LoadScript`/`LoadScriptSource`/`ReloadScript`/`CallLuaFunction` 5 处仍返
         `bool`，失败原因只在日志里。改它需要先定"脚本侧怎么拿到失败原因"（见第 4 点），故暂缓。
      4. **Lua 错误表映射**：把 `Error` 映射成 Lua 的 error table（`code`/`module`/`op`/`path`）形状未定，
         且 Lua 上下文刚在 ARCH-109 重做过；等有真实需求（mod 需要区分失败类型）再定。
      5. **`PackageBuilder::Result`（8 个值）与 `ScreenOpResult`（7 个值）并入 `ErrorCode`**：改动小但使用面宽
         （`ScreenOpResult` 有 46 处测试断言、包管理器两个 `switch` 转字符串），收益仅为"少两套枚举"，不急。
      6. **Job System 的失败上报**：job 抛异常现在**已经会打日志**（"Job threw and was swallowed"），
         比文档原先描述的好；但仍未写进 `JobHandle`，调用方拿不到。与 CONCURRENCY-005 一起处理。
- 说明：`TimeSystem::Initialize` 虽是 `void`，但头文件明确写了"never null and never throws"并提供了
  `TryXxx` 入口，这是**刻意的设计**而非静默失败；早期评估把它列为静默失败是不准确的，此处更正。
- [x] 不使用 `std::format`（2026-10-15 决定）：`Error.cpp` 原先用 `std::format` 拼诊断文本，现改为字符串
      拼接 + 一个本地十进制转换。理由：`std::format` 要求 MSVC 17.10+ / GCC 13+ / 较新的 libc++，而 CI 计划
      增加 MinGW 与 Clang（QUALITY-002），为一个诊断辅助函数给整个构建加工具链门槛不划算。
      规范里仍保留"新代码可用 `std::format`"，但**引擎叶子层与实时路径不用**（实时路径额外还有一次运行期
      格式串解析的开销）。若将来统一迁移，再连同 QUALITY-002 的新工具链一起评估。
- 验收：可失败初始化、加载与后端创建统一返回 `Result`；失败信息包含模块、操作、资源路径与底层原因；
  不再有"只写日志、调用方拿不到原因"的路径（渲染契约的重写按上一条随 RENDER-009 进行）。
- 设计说明：`Error` 不提供"记录并返回"的便捷函数。理由：模块在失败点自己 `LOG_ERROR(error.Message())`
  既能选频道、又能控制只记一次；若 `Error` 反向依赖 `Log`，叶子模块的分层就被破坏，且一次失败会被
  每一层重复记录。

### 4.1b 并发（Job System，新增 2026-10-11）

JobSystem 支持固定 worker、依赖任务、优先级和协助等待。已修的关闭与队列问题见 CONCURRENCY-007–009。

### CONCURRENCY-001：任务优先级细分与抢占语义（P2）

- [ ] 当前仅 Low/Normal/High 三级，且优先级只影响「入队顺序」、无抢占（运行中的 Normal 不会为 High 让位）。
      对「高优先级必须即时响应」的场景（如音频 underrun 抢救）仍不够；评估是否引入抢占或至少明确并文档化该语义。
- [ ] `Priority` 目前在 `SubmitRunnable` 里按 High/非 High 二分，`Low` 与 `Normal` 实际等价；补齐 Low 的降级调度（空闲时才跑）。

### CONCURRENCY-002：work-stealing 本地队列的调度策略（P2）

- [ ] 本地队列采用 LIFO，窃取采用 FIFO。量测竞争和溢出到共享池的频率后再调整容量和策略。

### CONCURRENCY-003：等待

- [x] 本调度器可协助执行任务。无可运行任务时等待进度信号。独立句柄可等待所属任务完成。
- [ ] 按实际负载评估是否需要批量等待原语。

### CONCURRENCY-004：可观测性与诊断（P2）

- [ ] 暴露 per-worker 队列深度、窃取次数、任务执行时长等统计，供 Debugger overlay 显示（对齐 Log 的 dropped 计数风格）。
- [ ] `PendingJobCount()` 目前是全局原子计数，无法区分「排队中」与「执行中」；补充细分计数。

### CONCURRENCY-005：异常与取消语义（P2/P3）

- [ ] 当前 job 抛异常被 `catch (...)` 静默吞掉，调用方无感知。评估提供 `on_error` 回调或把异常记录到 handle，供诊断。
- [ ] 依赖链上若某一依赖被丢弃（如 shutdown），下游 dependent 的 complete 语义需明确（当前会标 complete，但未执行 body）。

### CONCURRENCY-006：fiber / 同步原语（P3，暂缓）

- [ ] 当前为普通线程 work-stealing，无用户态 fiber。若未来需要「同步等待不阻塞 OS 线程」的协程式调度，
      再评估自研 fiber 或引入成熟库；短期不做。

### CONCURRENCY-007 / 008：JobSystem 停机与依赖（已修）

- [x] 停机关闭提交入口，执行完所有已接收任务后回收 worker。任务内调用停机只发请求。
- [x] 依赖归属同一调度器。句柄等待不再转发给全局实例，等待使用完成信号。
- [x] CTest 覆盖停机依赖链、跨实例依赖拒绝、并发提交与停机、重启。

### CONCURRENCY-009：JobSystem 性能复测

- [x] 待处理数直接读计数器。修复同一队列槽的并发读写，现使用队列级锁。
- [ ] 在目标平台测量提交、工作窃取与等待的吞吐。保留录制基线后再评估无锁实现。

### CONCURRENCY-010：Packager 哈希/压缩 fork-join（P2，新增 2026-10-22）

**背景**：`PackageBuilder` 构建循环里每个 asset 顺序执行「读源文件 → 逐块写 output → 逐块 FNV 哈希」，
`data_offset` 由前序 asset 字节数累加、chunk/asset section 按序序列化 `content_hash`，哈希与写盘交织、
天然单线程。哈希（及未来压缩）是纯 CPU、无共享可变状态，可并行；落盘顺序是包格式硬约束，必须串行。
桌面工具已将整个 build / verify 放到 JobSystem 的后台任务。块级并行待比较吞吐、内存和额外读取后再选方案。

- [ ] 两阶段拆分：阶段一（并行）一 asset 一 job（`packager:hash`）只算 FNV `content_hash`、写 `results[i]`、
      保持逐块流式不整读文件；阶段二（串行）按 asset 顺序写 output——累加 `data_offset` + 拷贝 payload +
      写入已算好的 `content_hash`。`!IsRunning()` 顺序回退。
- [ ] 压缩预留：未来非 store 压缩时，压缩也放阶段一（产出压缩块 + 压缩后 hash），阶段二串行落盘；压缩块
      缓冲策略（临时文件/分块）避免大包整包驻留内存。
- [ ] 验收：并行打包与单线程**逐字节一致**（content/manifest/header hash 全等）+ 顺序回退测试 + 大文件集压力，
      且 `Atom_Packager.PackageBuilder` 无回归。

### CONCURRENCY-011：音频流式解码统一 DecodeProducer 抽象（P2，新增 2026-10-22）

**背景**：三处手写 `std::thread` + `DecodeLoop` 样板功能同构、实现重复——`SDL3MixerStreamingSource`（`worker_`）、
`SDL3MusicSource`（`decode_thread_`）、`SDL3StreamingMusicSource`（`decode_thread_`）。三者是长生命周期生产者、
属专用线程（worker）而非 job，本项**不改其性质、不改成 job**，只统一抽象去重。

- [ ] 抽取 `DecodeProducer` 统一「启动/停止、填充 ring buffer、seek、错误上报、进度、线程 join / 退出等待」生命周期，
      三个 source 委托实现、只保留后端特定的读/解码细节，消除三份重复 `DecodeLoop` 样板（chunk 边界、seek、退出等待、join）。
- [ ] 验收：三 source 行为等价（播放中 seek / 停止后 seek 再播 / 播放中切换后端 / 退出不崩溃）+ producer 生命周期单测。

### CONCURRENCY-012：物理宽/窄相并行（P2，门槛触发，新增 2026-10-22）

- [x] 窄相首版按候选数量和 worker 数决定分批并行，按候选顺序归并。宽相和求解器当前串行。
      回归见 `Atom_Physics.Parallel`，压测入口为 `Example_Physics_Benchmark`。
- [ ] 在代表性场景验证阈值及跨平台吞吐，再决定宽相是否需要并行。

### CONCURRENCY-013：ThreadRegistry + ThreadDebugger（已落地）

- [x] `ThreadRegistry` 与 `ThreadDebugger` 已接入，Job worker、日志写线程及流式音频线程可观察。
- [ ] 如果增加专用生产线程，补齐其注册和退出回归。

### 4.2 音频

### AUDIO-001：Mixer / Bus 增益传播

- [!] Beta 阶段暂缓完整 Bus Graph 和 DSP 图。
- [ ] Atom 定义后端无关的 Master、Music、SFX、Voice、UI 逻辑总线。
- [ ] 后端只接收并应用最终增益，不向 `Media/Audio` 暴露 SDL/SFML 类型。
- [ ] 使用脏标记刷新受影响的活动 Source。
- 有效增益：`source gain × category bus gain × master gain`。
- 验收：修改分类音量后，已经播放的 Source 能确定性更新，同时仍允许模块自由组合。

### AUDIO-002：MusicCrossfade 自动化测试

- [ ] 为 Start、Reject、Replace、Cancel、零时长、大 dt、目标缺失和回调重入建立状态机测试。
- [ ] 验证相同 dt 序列产生相同状态和音量结果。

### AUDIO-006：Backend 热切换场景策略与测试

- [x] 切换协议落地为"先建后换 + 通知 + Quiesce + 原子替换 + generation"：创建失败是真回滚，旧后端在替换后才释放，source 由 `IAudioBackend::Quiesce()` / `IAudioSource::Detach()` 统一失效。
- [x] `Audio()` 不再抛异常（无活动后端时返回 `NullAudioBackend`），并提供 `TryAudio()` / `AcquireAudioBackend()`；后台加载线程不再因切换窗口 `std::terminate`。
- [x] 实测通过：播放中切换不再崩溃（原先 0xC0000005 / 堆破坏）、caller-owned source 安全析构、并发 `Audio()` 调用无异常、切换后 ID 由 `GetAudioBackendGeneration()` 判定作废。
- [ ] 在游戏处于正式 Gameplay 场景时禁止切换播放后端。
- [ ] 增加切换成功、未知后端、初始化失败和多个 Player 同时注销的**自动化**测试（当前为临时 harness 手工验证，已删除）。
- [ ] 后续为 Lua 提供受控的 Backend 设置接口；脚本不得直接访问具体 SDL3/SFML 类型。

### AUDIO-007：Music Seek 能力链

- [x] 分层落地：`MusicPlayer::Seek/GetPlayingOffset/GetDuration/IsSeekable` → `IAudioSource::SetPlayingOffset()->bool` + `IsSeekable()` → `IAudioDecoder::SeekToFrame()/IsSeekable()`。
- [x] 内置实现：WavProf（字节偏移）、SDL3Wav（内存游标）、Minimp3（`mp3dec_ex_seek`，采样级）；流式音源按"停线程 → 清缓冲 → 定位 → 重启"实现，buffered 音源直接移动播放游标。
- [x] 实测通过：解码器级 seek 与"从头解码并丢弃"逐字节一致；两个后端上播放中 seek、停止后 seek 再播、越界钳制均正确。
- [ ] 前向-only 解码器的回退策略：当前非 0 目标返回 `false`（只保留回起点），尚未提供"解码并丢弃"的近似实现。
- [ ] 如需 24-bit 内存优化，评估 `AudioSampleFormat::Signed24` 作为解码侧载体 + 推送路径转换（原因与代价见 `Backend/Composition/README-CN.md`）。（目前不需要）

### AUDIO-008：解码器注册链与职责边界

- [x] `AudioDecoderRegistry` 支持具名候选链：`Register` 首选、`RegisterFallback` 兜底、`Replace` 替换整条链、`CandidatesForFile` 按优先级返回。
- [x] 解码器用 `DecoderOpenStatus`（`Opened`/`UnsupportedFormat`/`InvalidData`/`IoError`）声明失败原因；`AudioClipLoader` 负责尝试循环、引擎格式校验与汇总诊断。
- [x] `.wav` 接入 SDL3 自带解码器（`SDL_LoadWAV`）作为兜底，覆盖 MS ADPCM / IMA ADPCM / A-Law / µ-Law；纯 PCM 仍走流式 WavProf。
- [ ] 补齐自研 WavProf 的压缩 WAV 支持后，移除或对调兜底顺序。
- [ ] 评估为 `.mp3` / 未来格式增加候选（当前 `SDLMIXER_*` 格式解码器全部为 OFF，`MIX_LoadAudio` 在本构建中无法解码任何格式）。

### AUDIO-003：设备 Stream 数量与复用 / 热插拔 / 空闲暂停

- [x] 改为"一个设备 + 每 source 一条转换流"：`SDL3AudioBackend` 只打开一条设备流（首次 Play 时打开，后端销毁时关闭），
      各 source 只持有一条 `SDL_CreateAudioStream(源格式 → mix 格式)`，由后端混音回调统一拉取/相加。
      播放一个 SFX 不再 `SDL_OpenAudioDeviceStream` / `SDL_DestroyAudioStream` 一次设备，默认设备迁移也只有一条流需要 SDL 迁移。
      见 `Backend/SDL3/Audio/SDL3AudioMix.hpp` 与 `Backend/Composition/README-CN.md`「一个设备，多个解码器」。
- [x] 订阅 `SDL_EVENT_AUDIO_DEVICE_ADDED / REMOVED / FORMAT_CHANGED`（`SDL_AddEventWatch` 只记录事件，`AudioDevice` 服务线程执行）：
      播放设备被移除时重建输出流；没有默认设备时关闭输出流并每秒重试，设备回来后自动恢复；格式变化只记录与 mix 总线不同的采样率；
      录音设备与无关设备忽略；启动时 SDL 的 ADDED 事件不会为静音游戏打开设备。
      验证：合成 REMOVED 后音频继续（`Playback device removed; output stream rebuilt ...`），合成 ADDED/FORMAT_CHANGED/录音移除均按预期忽略或只记日志。
- [x] 空闲暂停：连续 5 秒没有 source 处于 Playing 时暂停设备流（INFO），下一次 `Play()` 通过 `WakeForPlayback()` 自动恢复。
      验证：探针 Play 2 s → Stop → 5 s 后出现 `Output stream paused after 5 s without playback`，再次 Play 后 audible 帧计数继续增长（恢复成功）。
- [ ] 混音回调目前对每条 source 做一次 `SDL_GetAudioStreamData` + 一次浮点相加；高 voice 数（>32）时再评估单缓冲拉取或 SIMD/批量混音。
- [ ] 混音总线的采样率在首次确定后固定（默认设备换到不同采样率时由输出流转换）；如需彻底消除这次转换，可在无播放时重建全部转换流。
- [ ] 设备热插拔只用合成 SDL 事件验证过，尚未在"真拔蓝牙/切换默认设备"的物理场景回归；长时间压测（3 h）无异常。

### AUDIO-004：音频格式覆盖

- [!] 后续版本实现 OGG、FLAC 等格式（MP3 已通过 minimp3 支持）。
- [x] 每种格式实现独立 `IAudioDecoder` 并显式注册到 `AudioDecoderRegistry`（`.wav` 双实现 + 候选链，见 AUDIO-008）。
- [x] 队列/依赖说明：SDL3Wav 复用引擎已有的 SDL3 依赖，无新增第三方库与许可证。
- [ ] 选择新的解码器依赖时记录许可证、错误模型和流式解码能力。

### AUDIO-005：Effects 与 Plugins

- [!] Audio Bus、实时线程通信和性能基线稳定前不实施。
- [ ] Effect 与 Transition 分离：Transition 在逻辑帧更新，Effect 在音频 block 上处理 PCM。
- [ ] `IAudioEffect::Process()` 不分配内存、不做文件 I/O、不写同步日志、不持有阻塞 mutex。
- [ ] 先以内置 Gain/Filter 验证接口，再决定是否需要动态库 Plugin。
- [ ] 如引入 Plugin，必须定义 C ABI、版本、所有权、卸载和异常边界。

### 4.3 渲染

### RENDER-001：渲染后端与窗口进一步拆分

- [x] `IWindow`、`IRenderDevice`、`IRenderBackend` 已拆分；`RenderWindow` 只持有组合后的抽象后端。
- [x] 上层不再拥有或包含具体 `SDL3RenderWindow`；默认后端由 `RenderBackendRuntime` 注册为 `sdl_gpu`。
- [ ] 正式 GPU 资源只能由所属 RenderDevice 创建和消费；当前验证场景位于 SDL_GPU 内部 smoke target，不属于公共 RHI。
- [x] Native handle 仅存在于 SDL3 与 SDL_GPU 后端实现内部，不进入公共窗口/RHI 契约。

### RENDER-002：统一 RHI 与 2D/基础 3D Renderer

- [x] 已用 SDL_GPU 自定义 Shader 三角形、纹理 2D quad 与带 depth test 的旋转 3D mesh 验证底层能力。
- [ ] 将验证代码收敛为正式的 Buffer、Texture、Sampler、Shader、Pipeline、CommandBuffer/Pass 资源接口。
- [-] 已支持 source rect、atlas、scale、blend、camera、UTF-8/CJK 基础 text、layer、嵌套裁剪与 batching；rotation/origin、render texture 和复杂 shaping 待实现。
- [ ] 基础 3D 支持 vertex/index mesh、透视相机、depth buffer、纹理和最小 opaque pass；PBR、阴影与 Render Graph 延后。
- [ ] 不继续无限扩张 `IRenderTarget` 虚函数集合。

### RENDER-003：SDL_GPU 首个正式渲染后端

- [-] 作为新渲染架构的首个实现，与 RENDER-001/002 同步推进。
- [x] SDL 根据平台和构建时可用 Shader 格式自动选择 D3D12、Vulkan 或 Metal；Atom 不维护原生 API 选择逻辑。
- [x] 图形 API 由调用方显式选择：`RenderBackendId`（哪份后端实现）与 `GpuDriver`（哪条原生 API）是两个正交的轴，
      `ApplicationConfig::gpu_driver` / `RenderBackendConfig::driver` 可指定 Auto/D3D12/Vulkan/Metal；
      指定驱动不可用时回退 Auto 并记警告，`ATOM_GPU_DRIVER` 保留为开发者覆盖。
- [x] 呈现模式与窗口模式开放给用户侧：`PresentMode`（VSync/Mailbox/Immediate）、`WindowMode`（窗口化/无边框窗口/独占全屏；
      无边框窗口尺寸等于显示器分辨率即"无边框全屏"，不单列模式），
      启动时经 `ApplicationConfig`，运行期经 `RenderWindow::SetPresentMode` / `SetWindowMode`（延迟到帧边界生效），
      `Display/` 模块持有这套策略（`DisplaySettings` + `DisplaySystem`，帧边界应用）；
`Debugger/Panels/{Fps,Render,Display}Debugger` 三个面板分别答"多快 / 时间花在哪 / 谁在限制它"。
能力查询见 `IRenderDevice::SupportedPresentModes()`。
- [x] GLSL 是唯一人工维护源，CMake 总是生成并校验 SPIR-V，Windows 默认附加 DXIL，macOS 默认附加 MSL。
- [x] 已完成 device/window claim、command buffer、swapchain、render pass、pipeline、buffer、texture、sampler 与 depth 的最小闭环。
- [ ] 将最小闭环重构为可供 Renderer2D/Renderer3D 使用的正式 RHI 资源与命令接口。
- [x] 接入 `imgui_impl_sdlgpu3`，完成 resize、VSync、错误诊断和资源安全销毁的首轮闭环。
- [x] SDL_Renderer 后端实现已从 Atom 构建和源码删除，不提供运行时 fallback。
- 非目标：PBR、阴影、光线追踪、多队列异步计算和首期源码 Shader 热重载。

### RENDER-006：原生 Vulkan 与多后端

- [!] SDL_GPU 完成 2D textured quad、基础 3D mesh，并稳定 RHI 后实施。
- [ ] 复用 SDL 窗口，建立 Vulkan Instance、Device、Surface、Swapchain、descriptor 和同步对象。
- [ ] 复用同一 Shader manifest、Renderer2D 和 Renderer3D，上层仅通过后端 ID `sdl_gpu` / `vulkan` 选择。
- [ ] GPU 资源严格归属创建它的 device；不支持进程运行期间热切换后端。
- [ ] 增加两后端截图一致性、resize、设备错误和资源生命周期测试。
- [!] 已知平台约束（排查"帧率上不去"前先读）：SDL_GPU 的 D3D12 路径用 `CreateSwapChainForHwnd` 且
      `fullscreenDesc.Windowed` 恒为 true，即**没有真正的 DXGI 独占全屏**；`WindowMode::ExclusiveFullscreen`
      在这条路径上只是全屏窗口 + 显示模式切换，能否绕过桌面合成器（Independent Flip）由系统决定。
- [!] 实测修正（RTX 4060 Laptop + i7-13650HX）：不能从帧率推断呈现模式。Vulkan 四种窗口/呈现组合都落在
      143–151 fps，最初被误读为"Vulkan 被限制在刷新率"；`FrameTiming` 拆开后才看清那一帧是
      `CPU record 6.6ms / submit 0.05ms / wait 0.002ms`——**present 没有阻塞，144 是 CPU 录制成本的倒数**。
      排查顺序固定为：先看 record/submit/wait 的占比（`Render` 面板直接给判定），再怀疑 present 或驱动。
      待查：Vulkan 路径的 record 成本为何这么高（校验层已确认关闭；下一步是同一构建下换 D3D12 做对照，
      以及 `SDLGPU2D` 每次纹理上传都新建 transfer buffer 而非复用 `AcquireUploadBuffer` 池这一点）。

### RENDER-004：跨平台图片解码与纹理上传

- [x] TagLib 元数据字节、`Atom_Image` RGBA 解码和 Renderer2D GPU 上传已拆成独立阶段。
- [x] 使用固定 commit 的 stb 子模块；实现宏所有权、格式覆盖和失败日志记录在 `ImageDecoder` API 中，锁定提交记录在 `../../ThirdParty/README.md`。
- [ ] Windows、Linux 使用同一份 JPEG/PNG 输入做一致性测试，并覆盖损坏数据、超大尺寸、空封面和不支持格式；WebP 不在 stb_image 支持范围，需要单独 codec adapter。
- [ ] `DecodeImageFile(std::string)` 在 Windows 的非 ASCII 路径仍依赖 C runtime 窄路径行为；资产/VFS 应优先读入字节并调用 `DecodeImageMemory`，后续补 filesystem/IO adapter。

### RENDER-005：Atom 文本与字体系统

- [-] Renderer2D 已增加独立于 ImGui 的内存 Font、UTF-8 解码、FreeType 栅格与多页 GlyphAtlas；引擎已提供 `SystemFont` 英文 fallback 与 VFS/文件/内存三种 custom 字体加载。CJK 多字体 fallback、DPI 策略和 HarfBuzz shaping 仍待实现（W4 暂缓）。
- [x] 字形栅格结果保持后端无关，由 RenderDevice 上传 atlas；公共 API 不暴露 ImGui、SDL 或平台字体类型。
- [-] SDL_GPU/D3D12 的活动 glyph atlas 脏矩形上传会产生随机缺字；目前新增字形时回退为整页上传以保证像素正确。待 `RENDER-012` 的带版本、字节预算与截图 golden 的上传队列落地后，才能安全恢复分片上传。
- [x] 英文 ASCII 单词按整体换行、tab 对齐至列停靠点、CRLF 的 `\r` 被忽略；缺字尝试显示当前字体的 `.notdef` glyph。
- [ ] 完整 Unicode 换行（UAX #14）、词典断词、双向文本和 locale 规则不能继续堆在 `Renderer2D::ExpandTextOp`；应由 `TextLayout` 负责。
- [ ] `.notdef` 不是 fallback：需要 `FontProvider` 管理字体族、覆盖范围与回退链，并保证度量、baseline 和缓存键与实际选中的字体一致。
- [ ] atlas 尺号已量化到 0.5px，但图集/页面尚无内存预算与 LRU；淘汰必须与 GPU 延迟释放和正在录制的 draw packet 生命周期协同。
- [ ] FreeType 已提供字体加载、hinting、度量和字形栅格；连字、组合音标、阿拉伯文/Indic 重排、OpenType feature/variation/DPI 实例仍须由 HarfBuzz + TextLayout 路径提供。
- 现状：`atom::debugger::FontLoader` 只服务 Debugger 的 ImGui font atlas（英文 fallback + custom），不是 Atom Renderer 的字体实现，不应被正式游戏 UI 依赖。

### RENDER-007：SDLGPU 内部组件化

- [x] 完成 `Device`、`Encoding`、`Pipelines`、`Debug` 目录边界；共享 shader loader 与内置 2D pipeline factory 已落地。
- [ ] 将 `SDLGPUDevice` 内部的 ResourceStore 拆出，集中管理 texture、buffer、sampler、upload 和延迟释放。
- [ ] 将 CommandEncoder/RenderPass 编码从设备生命周期中拆出，设备只负责 device、window、swapchain 和 frame 状态。
- [ ] 保持所有 SDL_GPU native 类型留在 `Backend/SDLGPU`，不得泄漏到 `Render/` 或公共 RHI。

### RENDER-008：通用可附加 Shader Effect

- [ ] 用资源驱动的 `RenderEffect`/fullscreen pass 替代 `PostProcess2DEffect` 固定枚举和后端 `switch`。
- [ ] 支持 effect attach 到任意 RenderTarget/RenderPass，背景、卡片、文字和调试器互不误渲染。
- [ ] 增加 shader binding/uniform reflection 与布局 hash 校验；缺失变体必须返回明确错误。
- [ ] Gaussian、Glitch、Chromatic Aberration 迁移为普通内置 shader 包，保持旧 API 兼容包装直到迁移完成。

### RENDER-009：正式通用 RHI 与 3D

- [ ] 将当前 `IRender2DContext` 降级为兼容适配器，新增正式的 Buffer、Texture、Sampler、Shader、Pipeline、RenderTarget 和 CommandEncoder 契约。
- [ ] 让 Renderer2D/Renderer3D 只生成 DrawPacket、Material 和 RenderPass，不直接选择 SDL_GPU pipeline。
- [ ] 完成 mesh/index、透视相机、depth、材质和最小 opaque pass 的跨后端闭环；不得把 3D 特例加入 `SDLGPU2D.cpp`。

### RENDER-010：生产级文字后端

- [ ] 将现有 FreeType 单字体路径继续封装为 `FontProvider`、`TextLayout`、`GlyphAtlas`、`TextRenderer`，Renderer2D 不再直接解析 UTF-8 或管理字体文件。
- [-] 已以 pinned submodule 接入 FreeType 2.13.3（当前 Font raster provider）与 HarfBuzz 10.4.0；下一步由 `TextShaper` 消费 HarfBuzz，覆盖 CJK fallback、组合字符、阿拉伯文/Indic shaping 和 DPI 实例缓存。
- [ ] 决定轻量构建的 provider 策略，并统一错误和资源生命周期；stb 继续只服务图片解码，不再是 Atom 的正式字体栅格路径。

### RENDER-011：渲染回归护栏

- [ ] 增加 Null/Recording Render Backend，验证 frame/pass/资源顺序和释放协议。
- [ ] 增加 shader reflection/layout 校验、资源生命周期测试和截图 golden test，减少对人工验收的依赖。
- [ ] 覆盖 SDL_GPU 的 D3D12、Vulkan、Metal 运行时 shader variant 选择和区域后处理路径。

### RENDER-012：带字节预算的分帧纹理上传队列

- [ ] 将 GPU 纹理上传收敛为 RenderDevice/资源层拥有的队列：请求应包含优先级、字节数、完成状态和资源生命周期，而不是由各个 Renderer 在一帧内直接排空。
- [ ] 为每帧设置可配置的上传字节预算；超预算请求留在队列中，不能让一张大 RGBA 图片的 CPU 拷贝和 GPU copy pass 挤占当前帧。
- [ ] 支持按行或 tile 切分大纹理上传；纹理未完整就绪前使用明确的 fallback/旧纹理，且保证部分上传、延迟销毁和已录制 draw packet 的资源安全。
- [ ] 保持 CPU 图片解码在工作线程；引擎接受 `DecodedImage` 并复用它，禁止为同一资源在 Renderer 中再次解码。（`TextureCache::AcquireFromDecodedImage` 已是这条边界的起点。）
- [ ] 增加 Recording/Null 后端测试：验证帧上传字节不超过预算、分片顺序与像素正确性、优先级、取消/替换以及 shutdown 时资源释放。
- 验收：无论用户传入多大的封面或纹理，主渲染帧的上传工作都受预算上限约束；游戏侧不需要通过 sleep、手工拆帧或阻塞等待来规避卡顿。

### 4.4 模块边界与构建

### CORE-003：目录与命名收敛

- [ ] 继续清理空目录和错误命名；`Render/Shader/TODO` 空占位文件已删除。
- [x] 已删除早期 `Config` 目录；引擎配置应归属于各自的模块，而非新的通用目录。
- [ ] 明确 Public/Internal/Backend 的头文件边界。
- [ ] **Physics provider 目录命名（新增，2026-10-24）**：`Physics/Backend/Internal` 的归属正确，但单数
      `Backend` 易与根级 `Backend/` 混淆。下次纯机械路径迁移改为 `Physics/Backends/Internal`，并同步 include、CMake、
      测试和文档；不得与 contracts 解耦或新物理特性合并提交。
- [ ] **Filesystem mount 目录阈值（新增，2026-10-24）**：当前 `NativeFileSystem`、`MemoryFileSystem`、
      `PackageFileSystem`、`OverlayFileSystem` 规模仍可扁平放在 `Filesystem/`。当新增至少一个 mount provider 时，执行
      独立机械迁移为 `Contracts/` + `Mounts/{Native,Memory,Package,Overlay}`；它们是 VFS mount，不得误命名为
      `Backends/`。
- [ ] 首个 Beta 发布后，按实际目录和模块依赖重写架构地图。
- [x] **空壳模块清理（2026-10-24）**：已移除 `Media/Video/Video.*` 空壳及其 `Atom_Media` source-list 条目。未来 Video 必须先以 Experimental 设计和真实最小能力进入仓库。

### CORE-005：CMake target 与可移植性

- [-] 清理全局 include/link directories，改为 target 级依赖。（渲染链已拆为 `Atom_Backend_SDL3_Window`、`Atom_Backend_SDL_GPU` 与 `Atom_Backend_Render_Composition`。）
- [ ] 明确 PUBLIC/PRIVATE/INTERFACE 传播边界。
- [x] Shader 工具优先由 `VULKAN_SDK`/`PATH` 发现；SDK 根目录只允许作为本机 CMake cache 提示，仓库不保存绝对路径。
- [ ] 增加 install/export/package config 和 `Atom::*` 导出目标。

### CORE-006：未实现模块的正式 API 管理

- [x] Video 空壳已移除；后续 Video 在实现前不得进入稳定公共 API。
- [ ] 每个公开模块至少具备最小能力、错误返回和示例。
- 现状：无 Video 公开模块；重新引入前须完成 Experimental 设计、最小能力、测试和 README。

### CORE-008：外部 Shader 工具链

- [ ] 提供独立 `atom-shaderc`，读取用户自己的 `.atomshader` manifest、GLSL 源码和输出目录。
- [ ] 用户新增 shader 不得修改 Atom 内部 `Render/Shader/AtomShaders.cmake`；引擎只维护内置 shader 默认包。
- [ ] 工具负责 GLSL → SPIR-V，并按目标平台生成可选 DXIL/MSL 变体及 reflection metadata。
- [!] 本轮暂不实现编译器和外部项目 CMake 集成，先冻结资源包格式与公共 pipeline 描述。
- 关联：圆角 SDF 蒙版「可插拔」拆分与 shader 通用/专属分层的完整设计见 `../Plans/Specs/Subsystem-Plans-CN.md`（职责边界：游戏侧不得反向修改引擎侧 `AtomShaders.cmake`）。

### CORE-009：Utilities 目录职责与命名

- `Utilities/Utf8` 当前只负责 UTF-8 ↔ 宽字符转换，名称准确，暂不为了「看起来统一」改名。
- 如果后续扩展为 UTF-16、locale、路径规范化等完整编码服务，再整体迁移为 `Utilities/Encoding`，同时统一 target/API 和所有 include；不要只改目录名。
- `Utilities/Packager` 继续作为运行时/工具共用的资源打包模块；Utilities 按职责拆分，不建立一个集中式杂物目录。
- `atom-shaderc` 属于开发工具链，未来应放在 `Tools/Shaderc`（或独立工具仓库），不放进运行时 `Utilities`；它的输出是资源包，不是 Atom 核心库依赖。

---

## 5. P3：工程化与产品化

### QUALITY-001：自动化测试与性能基线

- [x] Test 目录已有 CTest，现配入 Windows MSVC 与 Linux GCC 的 PR 作业。
- [ ] 覆盖 Screen 生命周期、事件单次分发、音频 Registry、VoicePool、MusicCrossfade、Lua 错误路径和 Packager 边界。
- [ ] 建立音频并发、渲染缓存和主循环帧时间 benchmark。

### QUALITY-002：多平台 CI 与质量门禁

- 已有基础门禁：目标为 `master` 的 PR 会执行 Windows MSVC 与 Linux GCC 构建。
- [ ] 增加 Windows MinGW 与 Linux Clang 构建。
- [ ] clang-format、clang-tidy 或等效静态分析。
- [ ] AddressSanitizer、UndefinedBehaviorSanitizer；可用平台增加 ThreadSanitizer。
- [ ] 输出测试覆盖率报告。

### PRODUCT-001：SDK 与版本策略

- [ ] 公共 API/ABI 兼容策略。
- [ ] APKG 格式版本与兼容策略。
- [ ] CMake 安装、导出和消费者示例。

### PRODUCT-002：资产与开发工具

- [ ] 资源 import/cook、异步构建、依赖图和增量构建。
- [ ] Profiler、帧统计、Editor/Inspector。
- [ ] 安全的脚本与资源热重载。

### PRODUCT-003：动态链接发布配置

- [ ] 在公共 ABI、句柄所有权、异常/运行库策略稳定后，增加 `ATOM_BUILD_SHARED` 与 install/export 配置。
- [ ] 明确 Windows DLL、Linux SO、macOS dylib 的依赖部署、符号导出和版本策略。
- [ ] shader 资源保持独立包格式；C/C++ 动态链接不会改变 shader 的运行时加载方式。
- [!] 不把动态链接作为当前 SDL_GPU/RHI 重构前置条件，避免在 ABI 未冻结时引入部署和跨模块内存问题。

### CORE-007：源码许可证标头统一

- [ ] 按照统一的 MIT SPDX 规则为 Atom 自有源码统一标识。
- [ ] 删除旧的 `All rights reserved`，不修改 `../../ThirdParty` 中的上游标头。
- [ ] 将标头迁移作为独立机械提交，避免与功能改动混合。
- [ ] 未来处理时使用真实作者和可确认的首次年份；无法确认时不凭空推测。
- [ ] 未来处理时保留 `@file`/`@brief` 等有价值说明，不强制 `@author`、`@date` 和空的 `@attention`。
- 当前审计结果：Atom 自有 C/C++ 文件 161 个，其中 45 个仍含旧标头，9 个已有 SPDX。

```powershell
rg -l "All rights reserved" -g "*.h" -g "*.hpp" -g "*.c" -g "*.cpp" -g "!ThirdParty/**"
rg -L "SPDX-License-Identifier: MIT" -g "*.h" -g "*.hpp" -g "*.c" -g "*.cpp" -g "!ThirdParty/**"
```

---

## 6. 已接受的架构基线

以下决策原先分散在各路线文档中，现集中维护于本清单：

1. 首个正式渲染后端是 SDL_GPU；默认由 SDL 根据平台和设备选择 D3D12、Vulkan 或 Metal，Atom 不复制一套底层 API 选择逻辑。
   `GpuDriver` 只提供"钉住某条 API"的能力（排障、对比、玩家反馈复现），不改变这条基线：选择器仍归 SDL，Atom 只传名字。
2. SDL_Renderer、SDL_Texture 和 `imgui_impl_sdlrenderer3` 不再作为 Atom 运行时后端；无 GPU 测试应使用未来的 Null/Recording Backend。
3. RHI 同时面向 2D 和基础 3D，公共头文件不得暴露 SDL_GPU、Vk、D3D 或 Metal 类型。Renderer2D/Renderer3D 只产生渲染意图，后端负责执行。
4. GLSL 是唯一人工维护的 shader 源语言，优先生成 SPIR-V；DXIL/MSL 是可选离线变体。shader 资源与 Atom C/C++ 链接方式无关。
5. 原生 Vulkan 是后续并列后端，必须复用同一套资源描述、shader 包和上层 Renderer；进程运行期间不支持后端热切换，GPU 资源不得跨 device 共享。
6. SDL_GPU 每帧顺序固定为：获取 command buffer → 获取 swapchain → 上传动态数据 → 3D → 2D/UI → Debugger → 提交。最小化或暂时没有 swapchain texture 时跳过该帧，不忙等。
7. **后端分层规则**：上层只消费 Contract + Registry；Runtime 是唯一认识具体后端的层；Contract 头文件不得暴露任何后端 native 类型。

---

## 7. 文档归档规则

- 本文件是 Atom 架构整改、渲染路线、许可证迁移和后续任务的唯一汇总入口。
- 具体模块 API 和使用方式仍放在模块 README（例如 `Render/Text/README-CN.md`、`Layout/README.md`）。
- 已完成任务的详细排查过程不再单独维护历史报告；如其中存在可复用的根因或验收命令，应提炼后写入本文件。
- **Example 边界**：`../../Example` 下的应用（如 MusicCard）问题不进入本文件；引擎侧被示例暴露出的通用缺陷才在此记录。

---

## 8. 2026-10-29 端到端审计新增（RI-001 … RI-012）

编号说明：本轮新增条目用 `RI-xxx`，**不并入**上面的 `ARCH-*` / `CORE-*` / `CONCURRENCY-*`，避免历史引用失效。
每条都带可复现证据；没有证据的只写"疑似"。

### P0：阻塞 CI 门禁

#### RI-001：`Atom_Media.MusicCrossfade` 偶发卡死

- **现象**：ctest 报超时（45s/90s），进程仍活着、**CPU 占用 0**、没有任何输出。
- **复现率**：本轮约 20 次全量运行中出现 **2 次**（另有 12 次专项复现中出现 1 次）。同一测试此前 7 次连跑均通过。
- **证据**：`../../Test/Media/MusicCrossfadeTest.cpp` 全文 47 行，**没有任何循环、sleep 或等待**，全是
  `ATOM_CHECK(crossfade.xxx())`。所以卡死不在测试体，而在构造/析构或静态初始化路径。
- **影响**：这是"随机红灯"的典型来源。在 T4.2 把 ctest 接入 CI 之前必须先定案，否则门禁会被训练成
  "重跑一次就好"。
- **定位方向（未验证，按可能性排序）**：
  1. `NullAudioBackend` 之上的 `MusicPlayer` / `AudioMixer` 析构路径是否 join 了一个没人置位的等待；
  2. `Atom_Media` 静态链接的 SDL 音频子系统初始化在无设备时的阻塞（同类现象：`SDL_InitSubSystem(AUDIO)` 在
     某些 Windows 配置下会等设备枚举）；
  3. 测试进程退出时的静态析构顺序（`AudioMixer` 全局 vs `MusicPlayer` 局部）。
- **建议**：先用 `ctest --repeat until-fail:200 -R MusicCrossfade` 把复现率拉高，再对卡住进程 dump 调用栈
  （Windows 下 `procdump -ma` 或 VS 附加），不要靠猜。
- **验收**：该用例 200 次连跑零卡死；CI 加 `--timeout 90` 作为兜底。

#### RI-002：`Atom_Assets.ResourceManager` 偶发超时

- **现象**：与 RI-001 同一批运行中出现 1 次（90s 超时）。
- **证据**：该测试涉及 `AcquireAsync` / `PumpAsync`，本地 `Future` + `condition_variable`
  （`Concurrency/Future.hpp:55`）。异步等待与超时是同类风险。
- **建议**：与 RI-001 一起排查；若确认为等待实现问题，则属于 `Concurrency` 的架构条目，需单列。

### P1：结构与契约（本轮审计发现）

#### RI-003：`ecs::PhysicsBody2D::handle` 是假字段，组件在撒谎（**已修，2026-10-29**）

- **证据**：`ECS/Components.hpp:221-223` 声明 `handle`，注释写"engine-side body handle，1-based"；
  `Physics/Integration/Physics2DWorld.cpp:204` 一律写死 `shell->handle = 1;`；**全仓没有任何读取点**。
- **问题**：该组件自己的文件头规则要求"组件不持有资源句柄"（R2）。真实映射在
  `Impl::body_by_entity`（cpp:104）里。留着一个永远等于 1 的字段，比没有它更糟：下一个人会以为它能用。
- **建议**：删除字段；若将来真的需要"从实体反查 body"，暴露 `Physics2DWorld::HandleOf(entity)`。
- **验收**：字段删除后，`PhysicsBody2D` 只剩配置数据；编译期无引用错误。

#### RI-004：`Physics2DWorld::SetLinearVelocity` 对 kinematic 静默失效（**已修，2026-10-29**）

- **证据**：`.cpp` 的写回阶段对 kinematic 每步执行 `SetTransform` + `SetLinearVelocity({0,0})`，
  与 `SetLinearVelocity()` 的语义冲突：调用方设了速度，下一步被清零，且**没有任何返回值或日志**。
- **影响**：侧视角游戏（kinematic 角色）会得到"按键没反应"的谜题，正是本轮 demo 踩过的同一类问题。
- **建议**：非 Dynamic 返回 `false` 并在头文件写明；kinematic 的唯一驱动方式是写 `Transform2D`。
- **验收**：新增测试断言 kinematic 调用返回 false，dynamic 调用生效。

#### RI-005：`Physics2DWorld::bodies_` 每步重建，只为 `BodyCount()`（**已修，2026-10-29**）

- **证据**：`Step()` 末尾 `bodies_.clear(); reserve(); push_back(...)`，唯一消费者是示例 HUD 的
  `BodyCount()`（`TestGameScreen.cpp:322`）。
- **影响**：每固定步一次 vector 重建 + 一次整表遍历；与 `body_by_entity` 重复保存同一信息。
- **建议**：`BodyCount()` 直接返回 `impl_->body_by_entity.size()`，删除 `bodies_`。

#### RI-006：桥接层测试没有覆盖 demo 真正使用的路径（**已修，2026-10-29**）

- **证据**：`../../Test/Physics/Physics2DWorldTest.cpp` **从未调用 `SetLinearVelocity`**（demo 唯一的移动方式），
  而是用"每步传送 transform"驱动 kinematic body。
- **影响**：这正是本轮两个 bug 的共同模式——测试覆盖了自己造的那条路。桥接层被"打过勾"，但没被验证。
- **建议**：补 velocity 测试（dynamic 设速度后位移方向正确、被墙挡住）；并为 `handle` 补或删（见 RI-003）。

#### RI-007：`Atom_Debugger` 过度公开 `Atom_Runtime`（**已修，2026-10-29**）

- **证据**：`CMakeLists.txt:810` 为 `PUBLIC Atom_Runtime`，但**没有任何 Debugger 公开头文件 include `Runtime/`**
  （grep 为空），只有 `.cpp` 用到。
- **影响**：每个 overlay 消费者都被迫继承 Runtime/Window/Time/ECS 的链接依赖与包含路径。
- **建议**：改 `PRIVATE` 并全量构建验证。

#### RI-008：`Atom_Text` 公开依赖 `Atom_Assets`（不是简单改 PRIVATE）

- **证据**：`CMakeLists.txt:682` 为 `PUBLIC Atom_Assets`；原因是**公开头** `Render/Text/FontFileLoader.hpp:19`
  include 了 `<Asset/...>`。所以这条边是契约要求的，不能直接改 PRIVATE（架构审计初稿的修法有误，此处更正）。
- **影响**：所有 `Atom_Text` / `Renderer2D` / UI 消费者都传递依赖 `Atom_Assets` + `Atom_FS`。
- **建议**：把 `FontFileLoader` 的实现挪进 `.cpp`（只保留前向声明），或把它移出公开头文件集合。
- **验收**：`Atom_Text` 的公开头不再出现 `Asset/`；构建通过。

#### RI-009：`ActionState::Movement()` 把渲染器约定写进了输入层

- **证据**：`Input/ActionState.hpp:106-119` 注释与实现都写死"y 向下（对齐 Renderer2D）"和四个数字方向。
- **影响**：不渲染的宿主（服务器、headless 回放）会继承渲染器坐标约定；摇杆/模拟输入无处接入。
- **建议**：保留 `Axis()`；把 `Movement()` 注释改成"屏幕空间便捷函数，仅适用于四向数字输入"，
  或将来的 `Axis2D` 返回中性向量并显式声明所在空间。

#### RI-010：`IWindow::SetTextInputEnabled` 零调用方

- **证据**：`Backend/Contracts/Window/IWindow.hpp:91`，`SDL3Window` 实现了它，但树内没有调用者。
- **影响**：契约没有消费者就没有测试，回归了也没人知道（本轮修 IME 问题的成果靠人工验证）。
- **建议**：要么给 UI 文本框接上（T6.3 的键位/文本输入），要么加一个 `SDL3Window` 级测试
  （`Initialize` 后 `IsTextInputEnabled() == false`，`SetTextInputEnabled(true)` 后为 true）。

### P2：测试与细节

#### RI-011：`SceneLoaderTest` 把示例房间内容写进引擎测试（**已修，2026-10-29**）

- **证据**：`../../Test/Scene/SceneLoaderTest.cpp` 断言 shipped room 的实体数 10、精灵数 9、flip 数 1、gravity y==0、
  箱子坐标。本轮为此改了 4 次测试（每次改关卡内容都要改引擎测试）。
- **影响**：这正是"示例反向影响引擎"的测试版——不是代码依赖，是**测试耦合**。
- **建议**：引擎测试用内联文档断言结构与不变量（"每个实体都有 Transform2D/SceneEntityId"、
  "atlas 帧解析成 SpriteDesc"）；"shipped room 能加载"只断言加载成功与实体数 > 0。

#### RI-012：引擎不变量用 `assert()`，Release 下会消失（已在 `Shape.hpp` 显式标注，**未改实现**）

- **证据**：全仓仅 5 处真 `assert`：`Concurrency/WorkStealingDeque.hpp:45`、
  `Physics/Shapes/Shape.cpp:109/114/119`（形状访问器）。`ATOM_CHECK`（测试）不是 assert，是 `if + return`，
  所以测试在所有构建模式下都生效——这点没问题。
- **影响**：Release 下用错形状访问器会静默返回垃圾值，而不是当场炸。
- **建议**：要么改成带 `std::abort` 的 `ATOM_VERIFY`（不随 NDEBUG 消失），要么在头文件注释里明确
  "这些是 debug-only 契约检查，调用方必须先确认 `GetKind()`"。二选一，不要含混。
### RI-013：屏幕事件路径曾无视按键自动重复（**已修，2026-10-29**）

- **证据**：`ScreenManager::HandleEvent` 只转发事件、不检查 `KeyEvent::is_repeat`；`InputSystem` 自己对
  边缘查询过滤 repeats，但那条路径只覆盖 `IsActionPressed/Pressed`，不覆盖 Screen 的 `HandleEvent`。
- **现象（当时）**：按住 Space 暂停以 ~30Hz 反复切换，看起来像"暂停键坏了"；按住 R 会连续重载关卡
  （每帧 JSON 解析 + 新建物理世界 + 1000 个背景实体创建）。
- **修法**：过滤放在 `ScreenManager`（唯一入口），不是每个 Screen；`InputSystem` 的 repeats 保持不变。
- **回归**：`Atom_Runtime.ScreenManager` 新增小节——`is_repeat=true` 的 KeyPressed 不送达 Screen，
  KeyReleased 照常送达。
- **教训**：这条如果只靠"手工按键试一下"是发现不了的，因为按住不放时画面看起来只是顿了一下。

### RI-014：其余未修的性能与契约细节（2026-10-29 代码审计）

按影响排序，都是"记得住、暂时不用修"的量级：

| 编号 | 位置 | 问题 | 影响 | 建议 |
|---|---|---|---|---|
| RI-014a | `Render/Scene2D/Scene2DRenderer.cpp` `CollectOne` | 在 `ForEach<RenderTransform2D, SpriteRenderer>` 内部又做一次 `TryGet<Transform2D>`（插值需要） | 每个精灵每帧多一次 ECS 探针；1000 精灵约 5–15 µs，且多一组 cache line | 增加 `ForEach<Transform2D, RenderTransform2D, SpriteRenderer>` 实例化，三组件一次取到 |
| RI-014b | `Physics/Integration/Physics2DWorld.cpp` `Step` 返回值、`Runtime/GameEventQueue.cpp` `Drain` | 每步/每帧把 vector 或队列 **move 出去**，容量随之丢失 | 固定步 60Hz 下每秒数百次分配 | 返回 `std::span` 指向持久缓冲，或用 swap 保留容量 |
| RI-014c | ~~`Example/Homeless/Prototype/TestGameScreen.cpp` `DrawHud`~~ | **已作废（2026-11-24）**：该原型源码已删除（无人编译）；合法样例内容迁到 `../../Test/Content/SampleRoom`。其中的性能教训（HUD 字符串缓存）仍然适用 | 无 | 不再跟踪 |
| RI-014d | ~~`Example/Homeless/Prototype/TestGameScreen.cpp` `AddBackdrop`~~ | **已作废（2026-11-24）**：同上，源码已删除。世界绘制期裁剪作为引擎能力另行跟踪 | 无 | 不再跟踪 |
| RI-014e | `Physics/Integration/Physics2DWorld.cpp` 写回阶段 | kinematic 的 `Transform2D -> body` 推送在步进**之后**执行，即晚一帧生效 | 移动平台会慢一帧；当前无 kinematic 使用者 | 把 kinematic 推送挪到 `Step` 之前（与创建 body 同阶段） |
| RI-014f | `../../Test/CMakeLists.txt` | 端到端 slice 检查随 `--selftest` 一起被删除，目前没有替代 | "单元绿、组装死"重新变成无防护状态 | T4.2：把 slice 抽成静态库 + 独立 test target，走同一条窗口事件路径 |

### RI-015：第三个偶发超时的测试（`Atom_Assets.ScriptSourceLoader`）

- **现象**：2026-10-29 一次全量运行中 `Atom_Assets.ScriptSourceLoader` 90s 超时；同批另外两例见 RI-001/RI-002。
- **判断**：与 RI-001/RI-002 表现一致（进程无输出、无 CPU）。三者是否同源未知。
- **建议**：与 RI-001 一并排查；若确认为等待实现问题，统归于 `Concurrency/Future` 的等待语义。


## 9. Beta 准备与里程碑

本节接替原 TaskList。已通过的基础里程碑保留原任务编号，具体格式与契约以 Specs 为准。

| 里程碑 | 当前证据与排期 |
| --- | --- |
| M1–M3 | T0.1–T0.3、A0.1–A0.3、G0.1–G0.5、T1.1–T1.4、T2.1–T2.4、T3.1a/b、T3.2–T3.3 的源码基础和对应回归已具备。原 Prototype 实机路径已退役，当前示例为 Homeless。 |
| M4 / T4.2 | CI 已增加 CTest 与 90 秒单项上限。RI-001/002/015 在 Windows 本轮各重复 200 次通过，历史超时保留待观察。远端两个平台的首次门禁待 CI 运行。 |
| M4 / T4.3 | 补真实 Runtime 入口的重复打开、重启、卸载回归，并在支持的平台纳入 ASan/UBSan。断言 body、事件队列和 GPU 资源回到初始范围，覆盖窗口事件到应用的路径。 |
| M4 / T4.1 | Renderer2D 已有录制测试替身，Scene2D 已测排序、相机与插值。仍缺覆盖设备帧、多个 pass 与资源释放顺序的整合 harness。 |
| M5 / T5.1–T5.3 | Tilemap、对象层、图块碰撞、相机、逐帧动画首版已落地。 |
| M5 / T5.4–T5.6 | T5.4 定义 WorldManifest、稳定 ID 与同步世界会话和切块。T5.5 在稳定 ID 基础上补设置和存档接口，并梳理音频事件。T5.6 补实体检查、碰撞可视化、资源统计和帧耗时。均为后续功能。 |
| M6 / T6.1–T6.5 | 异步资源读取已可用，T6.1 的分块流送、取消、依赖与预算等待同步会话契约。T6.2 粒子首版可用。T6.3 手柄、重映射与可访问性待做。T6.4 玩法扩展留在游戏侧。T6.5 编辑器、联网、Mod 热卸载、通用 ECS DAG 和完整 3D 暂缓。 |
| SDK / PRODUCT-001、003 | Beta 二进制准入要求 install/export、明确 ABI 和所有权、着色器与依赖部署、源码树外项目验收。 |

保留的约定包括自研 JSONC、Scene Schema 声明版本集合、ECS 纯数据组件、独立物理世界和适配器、
渲染插值不回写世界、动作枚举归游戏、文本框获焦才打开 IME。示例仍按能力独立构建。
原清单中的 RI-008、009、010、011、014 继续引用本页原编号。当前 Packager 已消费文本输入，RI-010 的剩余工作是事件与焦点回归。
Renderer2D 已支持旋转四边形，G0.3 的剩余断点在 Scene2D 与 World2D 的 draw list、pivot 和裁剪边界。
完整 3D 物理、CCD 与复合形状保留为后续物理规划。

Homeless 验证过的通用候选按下列顺序排期。

- [ ] **P1，Runtime 契约。** 明确 GameScreen 构造完成后的系统注册点与 SceneEntityId 的查询作用域。
- [ ] **P2，展示与粒子。** 通用 UI 视口及 DPI 映射、DebugPanel 作用域管理、可选系统字体发现；
  粒子发射区域与预热分别评估。一致性测试通过后再替换各应用实现。
- [ ] **P2，按需求引入。** CPU 图像缩放及通用 ParallelFor。先验证确有稳定调用方或性能收益。

### Beta 代码审计

审计覆盖 506 个第三方以外的源码、头文件、构建、脚本或工作流文件。248 个 C/C++ 翻译单元均出现在当前
编译数据库。CMake 生成图未发现 Atom 引擎目标间的链接环或引擎反向依赖 Tools/Example，源码也未发现
引擎跨到此类目录或 Test 的直接 include。扫描以 Windows 构建和源码检查为基础。

- [x] **并发，局部止血。** worker 记录调度器归属，跨实例提交独立任务走共享队列。此前只看 worker 下标，
  两个实例下可能让外来线程写入另一个 worker 的单生产者本地队列。CTest 覆盖两个调度器之间的独立任务提交。
- [x] **JobSystem 终态与归属。** 见 CONCURRENCY-007 / 008。
- [ ] **P1，精灵旋转链。** Scene2D 计算了插值旋转，但交给 Renderer2D 的 draw item 未传递它。应连同 pivot、角度环绕与
  World2D 旋转后 AABB 裁剪一并定义，再添加捕获 draw item 的测试。
- [ ] **P1，测试夹具。** 5 个字体测试读取 HarfBuzz 子模块的 perf/test 内部路径。升级依赖前应核对许可与字形覆盖，
  固定项目测试所需的输入。
- [ ] **P2，文件边界。** `SceneSchema.cpp` 建议分字段解码、校验与文档组装，`Renderer2D.cpp` 按绘制记录、
  字形/文字与提交拆分。另已定位 `PackagerGui.cpp` 的目录列表、预览和界面状态可拆，但无需因此改动 FS 契约。
