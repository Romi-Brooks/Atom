# Atom Scene Schema v1（T2.1）

> 状态：**schema 已冻结**；解析器选型已定（§8：A 自研），实现见 T2.2。
> 更新日期：2026-10-29（新增 §4.6 Prefab 与 overrides、§6.4 Prefab 规则；T2.3）
> 关联：[统一清单](../Issues/Remaining-Issues.md) 的 T2.1 / T2.2 / T2.3。

本文定义 Atom 的关卡描述格式。T2.1 只做**格式与校验规则**，落地读取是 T2.2，Prefab 是 T2.3。

## 1. 目标与非目标

**目标**：一个可被 `git diff` 读懂、可被人类手写、可被程序严格拒绝的 Scene 文件；加载失败必须能指出"哪个文件、
第几行、哪个实体、哪个字段、为什么"。

**非目标**（v1 明确不做）：任意 C++/Lua 对象序列化、组件反射注册、跨 Scene 引用、嵌套 Prefab、二进制 cook
格式、编辑器的 round-trip 保真。

## 2. 总体约定

| 项 | 决定 |
|---|---|
| 语法 | **JSONC**：标准 JSON + `//` 行注释。**不允许**尾随逗号、块注释 |
| 编码 | UTF-8，无 BOM |
| 单位 | 世界像素、**y 向下**、旋转为弧度且逆时针为正（与 `Renderer2D` / `Camera2D` 一致） |
| 坐标 | 世界原点在 (0,0)，没有"场景偏移"字段；T3.1 的物理在边界处一次性换算米制 |
| 资源引用 | 只能 `res://...`（`AssetPath` 规则），禁止绝对路径、盘符、`..` |
| 版本 | `schema_version` 必填。文档是 v1 的历史描述；当前 loader 接受 **{1, 2}**（v2 只**新增**了 `physics` 块，v1 文档仍然有效），范围外的版本一律拒绝，不得"尽力解析"。见 §10 |
| 未知字段 | **一律拒绝**（防拼写错误静默生效），错误里给出最接近的合法字段名 |

## 3. 顶层结构

```jsonc
{
  "schema_version": 1,            // 必填，整数，必须等于 1
  "id": "test_room",             // 必填，[a-z][a-z0-9_]*，≤ 64，项目内唯一
  "name": "Test Room",           // 可选，显示名，≤ 64
  "entities": [ /* ... */ ]       // 必填，数组，可为空
}
```

## 4. 实体

实体有两种写法，二选一，不能混：

```jsonc
// (a) 内联实体：字段都写在这里
{
  "id": 2,                        // 必填，uint32，1..4294967295，场景内唯一，跨编辑稳定
  "name": "player",               // 可选，≤ 64，只用于调试与诊断
  "tags": ["active"],             // 可选，只允许 "active" / "static"
  "transform": { },               // 可选，缺省为下面的默认值
  "sprite": { },                  // 可选
  "camera": { },                  // 可选
  "lifetime": 1.5                 // 可选，秒；缺省表示没有 Lifetime 组件
}

// (b) Prefab 实例：身体在 prefab 文件里，这里只有身份和覆盖
{
  "id": 3,                                        // 必填，同 (a)
  "prefab": "res://prefabs/crate.prefab.json",    // 必填
  "overrides": { }                                // 可选，见 §4.6
}
```

`overrides` 出现在没有 `prefab` 的实体上是错误（没有东西可覆盖）。反之，`prefab`
实例上出现 `name` / `sprite` 等身体字段也是错误：那会让同一个字段有两个来源。

### 4.1 `transform`

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `position` | `[number, number]` | `[0, 0]` | 世界像素 |
| `rotation` | `number` | `0` | 弧度，逆时针 |
| `scale` | `[number, number]` | `[1, 1]` | 必须非零（负值合法，用于镜像；0 会拒绝） |

### 4.2 `sprite`

两种互斥写法：直接给纹理，或引用图集帧（`Sprite-Atlas-CN.md`）。

```jsonc
// (a) 直接纹理
{ "texture": "res://textures/player.png", "size": [32, 32], "pivot": [0.5, 1.0] }
// (b) 图集帧：rect / size / pivot / filter 都来自图集
{ "atlas": "res://atlases/terrain.atlas.json", "frame": "green" }
```

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `texture` | `string` | (a) **必填** | `res://` URI；与 `atlas`/`frame` 互斥 |
| `atlas` | `string` | (b) **必填** | 图集文档的 `res://` URI；必须与 `frame` 同时出现 |
| `frame` | `string` | (b) **必填** | 图集里的帧名 |
| `source` | `[number ×4]` | 缺省 = 整张图 | 仅 (a)；texel 矩形 `[x, y, w, h]`，`w`/`h` > 0 |
| `size` | `[number, number]` | 缺省 = `source`，再缺省 = 纹理尺寸 | 仅 (a)；世界像素，> 0 |
| `pivot` | `[number, number]` | `[0.5, 0.5]` | 仅 (a)；归一化原点 |
| `tint` | `[integer ×4]` | `[255,255,255,255]` | 每个通道 0..255 |
| `layer` | `integer` | `0` | 先按 layer 排序，越大越靠前 |
| `sort_key` | `integer` | `0` | 同 layer 内次级键 |
| `flip_x` / `flip_y` | `bool` | `false` | UV 镜像，不改变几何 |

在 (b) 里写 `texture`/`source`/`size`/`pivot` 是错误：这些数字由帧拥有，重复即"两个来源"。
`tint`/`layer`/`sort_key`/`flip_*` 两种形式都能写，因为它们是每次实例的艺术选择，而不是"它是什么"。

`layer` / `sort_key` / 实体 `id` 共同决定绘制顺序（见 `Render/Scene2D/README-CN.md`）。

### 4.3 `camera`

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `zoom` | `number` | `1` | 必须 > 0 |
| `viewport` | `[number, number]` | `[0, 0]` | 像素；`[0,0]` 表示"用渲染目标尺寸" |
| `active` | `bool` | `false` | 一个场景最多一个 `true`（见 §6.3） |

相机位置来自同一实体的 `transform.position`——**没有**独立的相机坐标字段，避免两处真相。

### 4.4 `lifetime`

`number`（秒，≥ 0）。存在即挂 `Lifetime` 组件；`0` 表示下一帧就过期。

### 4.5 `tags`

只允许 `"active"`（参与模拟）与 `"static"`（不被物理移动）。`pending_destroy` 是运行时内部标记，**出现在场景
文件里属于错误**。

### 4.6 Prefab 与 `overrides`

**Prefab 文件**（`*.prefab.json`，独立文件，可被多个场景引用）：

```jsonc
{
  "schema_version": 1,              // 必填，必须等于 1
  "kind": "prefab",                 // 必填，必须是 "prefab"（防止把场景文件当 prefab 用）
  "id": "crate",                    // 必填，[a-z0-9_-]*，≤ 64，工具与诊断用
  "entity": {                       // 必填；场景实体身体减去 id
    "name": "crate",
    "tags": ["static"],
    "transform": { "position": [0.0, 0.0] },
    "sprite": { "texture": "res://textures/crate.png", "size": [48.0, 48.0] }
  }
}
```

`entity` 里**不能**有 `id`（身份由实例给）、也不能有 `prefab`（v1 不支持嵌套，因此也不可能出现循环）。

**`overrides` 白名单**（实例可以改的字段，其余一律报错）：

| 块 | 允许覆盖 | 禁止 |
|---|---|---|
| 顶层 | `name`、`tags`（**整体替换**，不是并集）、`lifetime` | `id`、`prefab` |
| `transform` | `position`、`rotation`、`scale` | — |
| `sprite` | `tint`、`layer`、`sort_key`、`flip_x`、`flip_y` | `texture`、`source`、`size`、`pivot` |
| `camera` | `zoom`、`viewport`、`active` | — |

规则背后的意图：实例可以决定实体**在哪、长什么样（颜色/层级/朝向）、活多久**，但不能改变它**是什么**
（贴图、图集矩形、尺寸、轴心）。这样同一个 prefab 的两个实例不会漂移成两种不同的东西。`sprite` / `camera`
块只有在 prefab 本身有对应组件时才可覆盖，否则报"这个 prefab 没有 sprite，没有东西可覆盖"。

`tags` 用替换而不是并集：既要有"加上 static"，也要能表达"去掉 static"，并集两者都做不到。

## 5. 与 ECS 组件的映射（唯一真相）

| 场景字段 | ECS 组件 | 备注 |
|---|---|---|
| `id` | `SceneEntityId::value` | 实体身份；不是 `Entity` 句柄 |
| `name` | `Name::value`（可选） | 只用于诊断 |
| `tags` | `Active` / `Static` tag | 空组件，presence 即数据 |
| `transform` | `Transform2D` + `RenderTransform2D` | 两者都创建；显示副本初始等于模拟值 |
| `sprite` | `SpriteRenderer` | `texture` → `texture_uri`；图集帧把 `rect`/`size`/`pivot`/`filter` 填进来 |
| `camera` | `Camera2D` | `active` 不落组件，只影响创建顺序（§6.3） |
| `lifetime` | `Lifetime` | |

没有对应组件的字段**不允许**存在。`name` 在 C++ 里是可选组件：加载器应为有 `name` 的实体创建 `Name`，没有就不创建。

## 6. 校验规则

### 6.1 语法与结构

- 只接受 §3/§4 列出的键；任何多余键（含拼写错误）都报错；
- 同一个对象内**重复键**报错（JSON 允许，语义危险）；
- 数字必须是有限值，`NaN` / `Infinity` / `1e999` 报错；
- 整数不能写成 `2.0`（避免"看起来是整数"的浮点）；
- 每个 `id` 必须是 `1..4294967295` 的整数。

### 6.2 语义

- `id` 重复 → 报错并指出两处行号；
- `texture` 不是 `res://` → 报错；
- `scale` 任一维为 0 → 报错（退化矩阵）；
- `sprite.size` / `source` 的 `w`/`h` ≤ 0 → 报错；
- `camera.zoom` ≤ 0 → 报错；
- `tags` 含未知值或 `pending_destroy` → 报错；
- `overrides` 出现在没有 `prefab` 的实体上 → 报错（没有东西可覆盖）；
- `prefab` 实例上出现身体字段（`name`/`sprite`/`transform`/…）→ 报错（同一字段两个来源）；
- `overrides` 里出现白名单外的字段（含 `sprite.texture`）→ 报错，并给出最接近的合法名；
- `overrides.sprite` / `overrides.camera` 而 prefab 没有对应组件 → 报错。

### 6.3 相机唯一性

`active: true` 的相机**最多一个**。

- 有一个：加载器先创建它，因此它是激活相机（`FindActiveCamera` 取最低实体索引，这是实现细节而非格式契约）；
- 一个都没有：若场景里只有一个相机，用它；若有多个相机且都未标 `active`，**加载失败**（避免"哪个是相机"靠猜）；
- 多于一个 `active: true`：加载失败。

### 6.4 Prefab 规则

- 一个 prefab 是**平**的：`entity` 里不能再写 `prefab`。v1 的"不支持嵌套"就是"不可能有循环"的实现方式；
- prefab 加载失败（文件缺失、语法错、字段错）→ **整个场景加载失败**，不允许退化成"一个没有精灵的实体"；
- prefab 按 URI 在一次加载内缓存，因此同一 prefab 的多个实例只读一次文件；缓存不跨加载，改完 prefab 重新加载即生效；
- 实例可以在没有 `overrides` 的情况下使用 prefab，此时完全使用 prefab 的默认值。

### 6.5 全有或全无

任何错误都使整次加载失败，不做部分加载、不留半个世界。错误信息必须包含文件 URI，便于在编辑器/日志里跳转。

## 7. 错误诊断规范

两条不同阶段的错误，格式不同但都可定位：

**解析错误（第一个即返回）**

```text
res://scenes/test_room.scene.json:12:18: expected ',' or '}' after object member
```

**校验错误（收集，最多 32 条，一次返回）**

```text
res://scenes/test_room.scene.json: entity 7 ("crate"): sprite.pivot: expected 2 numbers, got 1
res://scenes/test_room.scene.json: entity 9: unknown field "spirte" (did you mean "sprite"?)
res://scenes/test_room.scene.json: entity 12: duplicate entity id 7 (first seen at line 24)
```

规则：

1. 每条错误包含 `uri`；
2. 语义错误尽量带 `entity id` 与 `name`；
3. 字段路径用点号从实体根开始（`sprite.pivot`），不写 C++ 类型名；
4. 未知字段给出最接近的合法名（编辑距离 ≤ 2 时）；
5. 同一个实体最多报 8 条，避免一个坏实体刷屏；
6. 不打印无关的展开上下文，日志里一行一条。

## 8. 解析器选型（已定：A 自研）

约束：解析器**不得**出现在 `ECS` / `Render` / `Scene` 的公共 API 里；T2.2 只把解析后的**值**交给建实体的代码。
两个候选：

**A. 自研 JSONC tokenizer（推荐）**
- 位置 `Utilities/Json/JsonReader.{hpp,cpp}`（`Atom_Json` target），约 500–700 行 + 测试；
- 天然给出 `line:column`，天然支持 `//` 注释，错误文案与 §7 完全一致；
- 无新依赖、编译开销小、可完全离线审计；
- 代价：我们自己维护；需要写清数字/转义/嵌套深度的边界测试（深度上限 64，字符串长度上限）。

**B. 引入 `nlohmann/json` 单头文件**
- 成熟、DOM 好用；
- 但 JSONC 注释要额外预处理（字符串内的 `//` 会误伤），`line:column` 需要自己接 `parse_error` 的 byte 位置
  反查行号，"未知字段 + 建议名"仍然要自己写一层包装；
- 增加约 1 MB 的第三方头，Debug 编译时间明显上升。

**决定：A（2026-10-25 确认）。** 理由与我们当初的判断一致：需求很窄（只读、严格、中文友好定位），自研的实际
代码量比"引入后包装一层"更小，也不给 `../../ThirdParty` 增加维护面。

实现落点：
- `Utilities/Json/JsonReader.{hpp,cpp}`：tokenizer + 递归下降，`TryParse()` 返回 `SyntaxError{line, column, message}`（错误码是 Core 的 `InvalidDocument`，与场景无关），
  `Parse()` 是其 `Result` 包装；
- `Scene/SceneSchema.cpp`：把 DOM 变成 `SceneDesc`，收集至多 32 条诊断；
- 若以后需要**写** JSON（存档 T5.5、工具），再补一个约 150 行的 writer，而不是现在预先引入库。

## 9. 示例与测试资源

合法内容在引擎自己的测试内容根，非法夹具在测试自己的目录——这条分界是刻意的，不是历史遗留：

| 文件 | 用途 |
|---|---|
| `../../Test/Content/SampleRoom/scenes/test_room.scene.json` | 合法样例；`Atom_Scene.SceneLoader` 加载它（实体 3/4 是 prefab 实例） |
| `../../Test/Content/SampleRoom/prefabs/crate.prefab.json` | 合法 prefab；被上面两个木箱实例引用 |
| `../../Test/Content/SampleRoom/atlases/terrain.atlas.json` | 合法图集；`Atom_Sprite.Atlas` 用它（`filter: nearest`） |
| `../../Test/Scene/Fixtures/invalid_unknown_field.scene.json` | 拼写错误拒绝 |
| `../../Test/Scene/Fixtures/invalid_duplicate_id.scene.json` | 重复 id 拒绝 |
| `../../Test/Scene/Fixtures/invalid_bad_version.scene.json` | 未知 `schema_version` 拒绝 |
| `../../Test/Scene/ScenePrefabTest.cpp` | prefab 与覆盖规则（用内存 provider，不碰文件系统） |

**为什么非法夹具不放 `../../Test/Content/SampleRoom`**：

1. 那是**合法内容根**，会被当作打包/加载的正面样例；放进去等于让"必须加载失败"的文件混进正常内容。
2. 它们的归属是 **loader 契约**，不是游戏内容：只有 `../../Test/Scene/SceneLoaderTest.cpp` 读它们，所以直接放在该测试旁边
   （`Test/Scene/Fixtures/`），用来断言"真实磁盘文件"也能被正确拒绝，且诊断里的行号/列号正确（用内联字符串测不出这两点）。
3. 现有约定：**合法内容跟着游戏走，非法夹具跟着断言它的测试走**——一个夹具只有唯一消费者时，它应该和消费者在同一个目录里。

地板阵列不在 v1 手写：几十上百块地砖必须由 T5.1 的 Tilemap 生成，样例只给房间里的少量实体。示例里的地板目前由 C++ 生成装饰，不参与场景文档。

## 9.5 后续版本预留（不得在旧版本里悄悄加字段）

- ~~`physics` 块~~ —— **已在 v2 落地，见 §10**；
- `tilemap` 层（tileset 引用、chunk 坐标）—— T5.1；
- `animation` / `animator` —— T5.3；
- Prefab 嵌套与 override merge —— T2.3 只做平面 Prefab；
- 跨场景引用与 `WorldManifest` —— T5.4。

以上任何一项进入格式都必须 `schema_version` 递增，并保留旧版本读取器的拒绝行为。

---

## 10. v2：`physics` 块（T3.1/T3.3 落地）

版本策略：**新增字段必须递增 `schema_version`**；loader 只接受声明支持的集合（当前 `{1, 2}`），集合外的版本
整份拒绝。接受 v1 不等于"尽力解析"——它是明确声明的兼容范围，v1 文档按"没有 physics"读取。

### 10.1 顶层 `physics`（可选）

```jsonc
"physics": {
  "gravity": [0.0, 0.0],        // 可选，米/秒²，**物理坐标系（y 向上）**；缺省 [0, -9.81]
  "pixels_per_meter": 100.0     // 可选，> 0；缺省 100
}
```

为什么在场景级而不是实体级：两者都是世界的属性。两个实体对"一米是多少像素"意见不一致，就是一个静默的单位
bug。集成层（`Physics2DWorld`）必须用**同一个** `pixels_per_meter` 创建，`SceneDesc` 因此带着这个值。

### 10.2 实体 `physics`（可选）

```jsonc
"physics": {
  "kind": "static",                         // static | kinematic | dynamic
  "shape": { "box": [200.0, 12.0] },        // 半宽高，**像素**（与其它尺寸同一单位）
  // "shape": { "circle": 25.0 },           // 半径，像素；与 box 互斥
  "density": 1.0,                           // 可选，>= 0
  "friction": 0.5,                          // 可选，>= 0
  "restitution": 0.0,                       // 可选，0..1
  "sensor": false                           // 可选；true = 只上报接触，不产生解算响应
}
```

- `shape` 必填，`box` 与 `circle` **互斥**（两个都给是错误，不是"优先取一个"）。
- 尺寸用像素，因为文档里所有尺寸都是像素；loader 除以 `pixels_per_meter` 换成米，**只有这一处换算**。
- 角度：屏幕 y 向下、CCW；物理 y 向上。loader 与集成层各翻转一次符号，符号错误会表现为"旋转方向反了"。
- 行为归属：`dynamic` 的 `Transform2D` **由物理写回**；`kinematic` 由代码写 `Transform2D`、集成层再推给物理；
  `static` 两者都不动。

### 10.3 已知限制

- 一个实体一个形状（多 fixture 留待后续），没有关节、没有 CCD。
- 没有射线/点查询（T3.1a 时明确延后，等真实调用方）。
- `physics` 不参与 Prefab override 白名单：目前只能在 Prefab 本体里定义，实例不能只改尺寸/类型。