# APKG Manifest、压缩与 Packager 拆分计划

> 状态：**计划稿**（2026-12）。本文只确定方向与接口，不包含实现。
> 目标：用 JSON manifest 取代“整目录 glob + pack”的粗粒度打包；把 `AtomPackagerTool`（GUI）和
> `AtomPackagerTool_tui`（终端）拆成两个可执行文件；为 zstd 压缩和后续加密预留格式与工具接口。
> 本轮不实现压缩/加密，只写计划。

## 0. 已确定的方向

- **Manifest 用 JSONC**，复用 `Atom_Json`（严格 JSON/JSONC reader），不写自定义 parser。
- **两个可执行文件**：
  - `AtomPackagerTool_tui`：终端入口，同时提供 `plan/validate/pack/list/verify` 和交互 TUI；
  - `AtomPackagerTool`：桌面 GUI 入口，不承担脚本命令。
- **压缩用 zstd**；默认 level 3、chunk 64 KiB，chunk 大小由用户在 manifest / CLI 设置，范围 4 KiB–4 MiB。
- **外部文件用相对路径**（例如 `../../VICTRY.OGG`），不是网络 URL；manifest 用关键字显式标记，解析器必须 warning。
- **`--strict` 可用但不默认**；GUI 提供一个 setting 开关。
- 加密、签名、威胁模型**放到本文最后**，本轮不定方案。

## 1. Manifest

### 1.1 路径语义

- `source` 默认相对 **manifest 文件所在目录**，不是进程 CWD；这样可以整目录移动。
- 默认只允许 manifest 根目录内的路径。`..` 逃逸必须配合 `"external": true`，并触发 warning。
- 外部路径仍然走本地文件系统，不引入网络模块。未来若加网络，用单独的 `source_type: "url"`，与本次的 `external` 区分。
- `source` 不允许绝对路径（会破坏可移植性）；确需绝对路径时由 CLI `--add` 显式传入，而不是写进 manifest。

### 1.2 Schema

```json
{
  "version": 1,
  "package": "Homeless",
  "defaults": {
    "compression": "auto",
    "chunk_size": 65536,
    "recursive": false
  },
  "entries": [
    {
      "source": "Content",
      "prefix": "",
      "include": ["/model/*.png", "/core/*", "/audio/**/*.ogg"],
      "exclude": ["/core/tmp/**"]
    },
    {
      "source": "../../private/VICTRY.OGG",
      "destination": "Audio/VICTRY.OGG",
      "external": true,
      "compression": "store"
    }
  ]
}
```

字段：

| 字段 | 作用域 | 说明 |
|---|---|---|
| `version` | root | manifest schema 版本，当前 `1` |
| `package` | root | 可选，包名/日志用；不决定输出路径 |
| `defaults` | root | 默认 `compression`、`chunk_size`、`recursive` |
| `entries[].source` | entry | 文件或目录，相对 manifest 目录 |
| `entries[].prefix` | entry | 目录条目的包内前缀，`""` 表示根 |
| `entries[].destination` | entry | 单文件条目的完整包内路径；与 `prefix` 二选一 |
| `entries[].include/exclude` | 目录 | 相对 `source` 的确定性 glob；省略 `include` 时默认 `**/*` |
| `entries[].recursive` | entry | `true` 时 `*` 跨 `/`（等价于 `**`）；默认 `false` |
| `entries[].external` | entry | `true` 允许 `..` 外部路径，必须 warning |
| `entries[].optional` | entry | 缺失只 warning、不失败 |
| `entries[].compression` | entry | `auto` / `store` / `zstd` |
| `entries[].chunk_size` | entry | 字节数；覆盖 defaults |
| `entries[].kind` | entry | 可选，覆盖扩展名推断（见 `.ttc` 问题） |

规则：

- `prefix` 与 `destination` 不能同时出现；目录条目不能用 `destination`。
- 同一个包内路径出现两次 → error，不依赖“后写覆盖”。
- 目录 `include/exclude` 使用项目自己的确定性 matcher（只支持 `*`、`**`、`?`），不用 `fnmatch`/`std::regex`，并写测试。
  默认 `*` / `?` 不跨目录；`**` 跨目录；`?` 匹配单个非 `/` 字符；pattern 前导 `/` 表示相对 `source` 根，可省略。
  `entries[].recursive: true`（或 `defaults.recursive: true`）时，`*` 等价于 `**`；`?` 仍是单个非 `/` 字符。
  `include` 省略时默认 `**/*`；`exclude` 在 `include` 之后应用。
- 目录 entry 的 `source` 是根；pattern 匹配到 `<source>/<相对路径>`，包内路径是 `prefix + 相对路径`。
- `external: true` 的条目在 `validate`/`plan`/`pack` 三个阶段都输出 warning；`plan --json` 带 `external: true` 与解析后的绝对路径。
- `optional` 缺失输出 warning；`--strict` 时 warning 变 error，适合 CI。
- 输出路径不在 manifest 里，由 `--output` 指定；同一份 manifest 可打不同目标。

### 1.3 `plan` / `validate`

```sh
AtomPackagerTool_tui validate --manifest homeless.apkg.json
AtomPackagerTool_tui plan     --manifest homeless.apkg.json --json
AtomPackagerTool_tui pack     --manifest homeless.apkg.json --output Homeless.apkg
```

- `validate`：只解析、检查 schema/路径/重复/外部标记/缺失 optional；退出码 0/2。
- `plan`：输出最终排序后的 asset 列表、来源、包内路径、大小、压缩方式、chunk 大小、warnings。
  建议支持 `--json`，供 LLM/CI 先审阅计划再执行。
- `pack`：先 `plan`，再写入；`--strict` 把 warning 当失败（可选，不默认）；`--force` 允许覆盖输出。
- `external` 默认允许但一定 warning；CI 可以显式加 `--strict`，GUI 提供一个默认关闭的 Strict setting。

### 1.4 Manifest 位置、glob 与 GUI 编辑范围

1. **目录 + glob 和单文件条目并存，不引入单独的 `files` 数组。**
   - 目录条目用 `include/exclude` 做批量打包，例如：
     ```json
     {
       "source": "Content",
       "prefix": "",
       "include": ["/model/*.png", "/core/*", "/audio/**/*.ogg"],
       "exclude": ["/core/tmp/**"]
     }
     ```
     - `/model/*.png`：`Content/model/` 下直接的 png（不递归）；
     - `/core/*`：`Content/core/` 下直接的文件；
     - `/audio/**/*.ogg`：`Content/audio/` 下递归的 ogg；
     - 如果确实希望 `/core/*` 本身跨目录，给该 entry 加 `"recursive": true`：
       ```json
       { "source": "Content", "prefix": "", "include": ["/core/*"], "recursive": true }
       ```
       等价于默认语义下的 `/core/**`。默认 `false`，所以 `*` / `?` 不跨目录。
     - `include` 省略时默认 `**/*`，这是开发自己的选择；错误文件被打进包由开发负责，`plan` 只负责把最终列表展示出来。
   - 单文件条目用 `source` + `destination` 精确控制（例如 `../../private/VICTRY.OGG`）。
   - 需要精确排除某个文件时，用 `exclude` 或改为单独 entry；两者都支持。

2. **Manifest 位置不设约定。**
   - 文件放哪里由调用方决定：`--manifest <path>` 指向它即可；
   - `source` / `include` 都相对 manifest 所在目录解析（单文件条目的 `source`；
     目录条目的 `source` 根），这样 manifest 可以随项目移动；
   - 输出路径仍由 `--output` 给，不在 manifest 里。

3. **GUI v1 只读取/预览，不编辑 manifest。**
   - GUI 打开 manifest → 展示 plan/asset 列表/warnings → 选择 output/compression/Strict → Pack；
   - Strict 是 setting 开关（默认 off），不改变 CLI 默认行为；
   - manifest 的增删改由 IDE/LLM 直接改 JSON，避免 GUI 表单与 JSON 两份真源。

## 2. `AtomPackagerTool_tui` / `AtomPackagerTool` 拆分

### 2.1 目标

- `Atom_Tool_PackagerCore`：`PackageBuilder` + manifest + `PackagerOperations` + 压缩/校验，无窗口/渲染。
- `Atom_Tool_PackagerTui`：输出 `AtomPackagerTool_tui`，链接 Core；提供命令和 TUI；**不链接** Renderer2D/Media/Shaders。
- `Atom_Tool_PackagerGui`：输出 `AtomPackagerTool`，链接 Core + `PackagerPreview` + Renderer2D/Media/ImGui。
  打开 manifest 后展示 plan/asset 列表/warnings，提供 output、compression、Strict setting（默认 off）和 Pack。
- CMake 选项 `ATOM_BUILD_PACKAGER_GUI`（默认 ON 桌面，OFF CI/headless）。
- `PackagerGui.cpp` 不再包含打包核心逻辑；只负责 UI、预览、文件对话框。

### 2.2 迁移

- **不保留 `packager_tool` 旧名称/别名**；实现时直接删除旧 target/output，CMake 与脚本全部改用 `AtomPackagerTool_tui`。
- 新的 CMake 使用 `AtomPackagerTool_tui pack --manifest ... --output ...`。
- 两个 exe 都由同一 Core 构建，避免逻辑分叉。

## 3. zstd 压缩

### 3.1 策略

- 算法：zstd；打包级别默认 3，CLI 可 `--zstd-level`。
- `chunk_size`：默认 64 KiB；允许范围 4 KiB–4 MiB；manifest `defaults`/`entries` 可设，CLI 可覆盖。
- `auto`：png/jpg/jpeg/mp3/ogg/zip 等已压缩格式 store；wav/json/lua/模型等 zstd；小于 4 KiB 的文件 store。
- 每个 chunk 独立压缩；一个 asset 可以有多个 chunk（`chunk_count` 已存在）。
- 压缩在哈希/写入前完成；`stored_size` 写压缩后大小，`logical_size` 写原始大小，`compression` 写 zstd id。
- 确定性：固定 zstd 版本/level/线程数；同一输入应产出字节一致的包（签名前）。

### 3.2 Reader 改造

当前 `PackageFileSystem` 只接受 `compression_store`，且 `PackageReadFile::ReadLogical` 对 chunk 做线性扫描。压缩后：

- `ChunkSpan` 增加 `stored_size`、`logical_size`、`compression`，以及累计逻辑偏移。
- `ReadAt` 用逻辑偏移二分查找 chunk；解压目标 chunk 到缓存，再拷贝。
- `ReadNext` 保持顺序解压状态；`Seek` 重置到目标 chunk。
- 每个 `PackageReadFile` 缓存 1–2 个解压 chunk，避免逐次解压。
- `VerifyContents` 对解压后的 logical bytes 计算内容哈希；对 `stored_size/logical_size` 做上限检查，防解压炸弹。
- 音频流式（`MusicPlayer`）和 `ReadAll` 类型（字体/图片）都必须通过同一 `IFile`，不能出现“有的路径能读压缩、有的不能”。

### 3.3 收益/代价

- 收益：包体积、下载/安装、磁盘 I/O、加载时间。
- 代价：打包 CPU、运行时解压 CPU、内存缓存、依赖 zstd、随机访问复杂度、chunk 太小比率差。
- 不建议压缩已压缩媒体；`auto` 必须能跳过。
- 压缩后再加密（未来）；不要压缩密文。

## 4. APKG 格式影响

- 现有 `chunk_entry` 已经有 `stored_size`、`logical_size`、`compression`、`chunk_count`；压缩不需要重做格式，只需要 reader/writer 支持。
- 旧 reader 遇到 `compression != store` 会拒绝，这是安全的；新 reader 读旧 store 包兼容。
- 加密/签名的 section 会牵涉 `version`/`flags`：manifest 的未知 section 会被旧 reader 跳过，因此**签名/加密包必须 bump version 或设置必须被识别的 flag**，不能让旧 reader 静默接受。
- 加密/签名方案、密钥管理、威胁模型见附录；本轮不排期。

## 5. CMake 接入

- `../../Example/Homeless/CMakeLists.txt` 的 `file(GLOB_RECURSE CONFIGURE_DEPENDS)` 替换为 manifest 调用：

```cmake
add_custom_command(OUTPUT "${output}"
    COMMAND $<TARGET_FILE:Atom_Tool_PackagerTui> pack
            --manifest "${CMAKE_CURRENT_SOURCE_DIR}/Homeless.apkg.json"
            --output "${output}"
    DEPENDS Atom_Tool_PackagerTui "${CMAKE_CURRENT_SOURCE_DIR}/Homeless.apkg.json")
```

- manifest 应随包内容变化而更新；内容文件的依赖可由 manifest 的 `plan` 输出/生成的 depfile 提供，避免再手写 `GLOB`。
- `Homeless.apkg` 与 `HomelessMenu.apkg` 各自一个 manifest；菜单包的字体用 `external: true` 的相对路径（或本地 manifest），CI 没有该文件时 `optional: true` + warning。

## 6. 测试与验收

- Manifest：schema、路径逃逸、`external` warning、`optional` 缺失、重复路径、大小写/Unicode、include/exclude。
- 压缩：store/auto/zstd 三种、单 chunk/多 chunk、随机 `ReadAt`、`ReadNext`、音频 seek、解压炸弹上限。
- 兼容：旧 store 包可读；新压缩包被旧 reader 拒绝；损坏 chunk 报错。
- 确定性：相同 manifest + 输入 → 字节一致；zstd 版本/level/线程固定。
- 拆分：`ATOM_BUILD_PACKAGER_GUI=OFF` 时只构建 `AtomPackagerTool_tui`，不拉 Renderer2D/Media/Shaders。
- 现有 Homeless/Menu 打包流程回归。

## 7. 迁移顺序

1. 引入 manifest 解析/`validate`/`plan`，先不压缩（store-only），CMake 改用 `AtomPackagerTool_tui`。
2. 拆 Core/TUI/GUI 三个目标，GUI 不再提供打包命令。
3. 实现 zstd 压缩与 reader 的 chunk 解压、缓存、校验。
4. 视需要再做加密/签名（附录）。

## 8. 待定问题

- 暂无。manifest 字段、压缩、工具命名均已确认；实现前只做细节评审。

## 附录：加密/签名的威胁模型（延后）

目标：发布时提高私有模型、贴图、媒体被直接解包/复用的成本。注意客户端加密不是绝对 DRM：能渲染就能在内存中得到明文；需要强保护时考虑服务端下发、平台 DRM、代码混淆和许可协议。

候选方案（未定）：

- 正文 AEAD：AES-256-GCM 或 XChaCha20-Poly1305，按 chunk 加密；压缩后加密。
- 密钥封装：RSA-OAEP 或 ECDH（X25519）+ HKDF，按包/按用户包装 content key。
- 签名：Ed25519/ECDSA/RSA-PSS + SHA-256；FNV 不能当安全哈希。
- 格式：签名/加密 section、version/flags、旧 reader 拒绝策略。
- 密钥管理：编译进客户端、按用户 license、平台 Keystore/TPM；轮换与吊销。
- 依赖：OpenSSL/mbedTLS（RSA）或 libsodium（XChaCha/Ed25519）；不要自己实现密码学。

这些在压缩/manifest 稳定后再单独评审。
