# 截图
<img width="1920" height="1080" alt="Capturer_2026-11-28_171400_771" src="https://github.com/user-attachments/assets/7a3f42dc-c5d8-41f9-9e30-ddb111d0edbc" />
<img width="1920" height="1080" alt="Capturer_2026-11-28_171538_488" src="https://github.com/user-attachments/assets/ffa4c050-3674-4c03-9551-d4c9ce6cc3dd" />
<img width="1920" height="1080" alt="Capturer_2026-11-28_171756_568" src="https://github.com/user-attachments/assets/f4de6342-b79e-4bb1-9a09-be27c1f6d17e" />



# Simple Denser Peds (SDP)

GTA: San Andreas（1.0 US）的路人数量 / 生成距离调整插件。

原版 SA 街上的路人被三层东西卡住：popcycle 的每区域上限（市区 20）、`CPopulation::MaxNumberOfPedsInUse`（默认 25），以及**生成速率**本身——即便把前两层都调高，街上也只会稳定在 20 个左右。这个插件补的是最后那一层：按你设定的目标，在玩家周围的**人行道节点**上，用游戏自己的 `CPopulation::AddPed` 补人。

因为创建走的是原版函数，所以补出来的路人有原版行人的**基础 AI**：会被枪声吓跑、会躲避、会沿人行道逛街，而不是"会走路的木头人"。

需要说明的是：**坐下、看橱窗、几个人凑在一起聊天**这类行为，在 SA 里来自地图里的 attractor（吸引点，如长椅、商店橱窗）系统，由 `CPopulation::AddPedAtAttractor()` 生成并赋予对应任务。本插件只把人放在**行人路径节点**上并给予普通行走任务，所以**不会**复现这些 attractor 行为——它们会走、会反应，但不会自己找地方坐下或加入聊天圈。

---

## 特性

- **目标人数可控**：全局目标 + 按区域类型（`zone`）单独设置
- **生成速率可控**：每秒补多少人
- **生成距离可控**：最近 / 最远半径，节点缓存半径与缓存上限都可调
- **只刷在行人网络上**：车辆路径节点被排除；再用游戏自己的 `IsPositionClearForPed` 做位置校验
- **原版高度**：用 `FindGroundZFor3DCoord + 0x858624` 的原版公式计算站立高度，不会悬空也不会陷地
- **原版淡入**：只把 ped 的 clump alpha 置 0，之后交给引擎自己每帧 +0x10 拉回 255
- **防重叠**：与场上任何路人保持最小间距（可开关、可调）
- **HUD / 日志**：左上角实时显示人数、目标、池占用；日志可追踪每一次生成与拒绝原因

---

## 依赖与前置

| 项目 | 说明 |
|---|---|
| 游戏版本 | **GTA SA 1.0 US**（`gta_sa.exe` 14,383,616 字节） |
| ASI Loader | 任意（Ultimate ASI Loader / ModLoader 均可） |
| 池子扩容 | **必须**：用 OpenLimitAdjuster 把 `Peds` 和 `PedIntelligence` **设成同一个值**（建议 240–500） |
| 可选 | MixSets：用来调 `PedDespawnOnScr/OffScr`、`PedDrawDist`（见"让路人更远"） |

> `PedIntelligence` 必须和 `Peds` 同值，否则人一多就会崩。
> 实测 fastman92 Limit Adjuster 在某些环境不稳定，OpenLimitAdjuster 正常。

---

## 安装

1. 把 `SimpleDenserPeds.asi` 放进游戏根目录；
2. 首次运行会自动生成 `SimpleDenserPeds.ini`；
3. 改 ini 后重启游戏生效。

---

## 三种典型配置

### 1. 稳妥版：街上人多但不夸张

```ini
[Spawner]
Enable=1
TargetMax=120
PerSecond=30
MinDistance=30
MaxDistance=50

[Advanced]
NodeCacheRadius=130
NodeCacheMaxNodes=6000
PedSpacingEnable=1
PedSpacing=1.3
```

### 2. 密集版：市中心满街人（推荐日常用）

```ini
[Spawner]
TargetMax=200
PerSecond=80
MinDistance=40
MaxDistance=80

[Advanced]
NodeCacheRadius=120
PedSpacingEnable=1
PedSpacing=1.2
```

### 3. 远距离版：能看到很远的地方也有人

```ini
[Spawner]
TargetMax=200
PerSecond=150
MinDistance=100
MaxDistance=300

[Advanced]
NodeCacheRadius=350
NodeCacheMaxNodes=12000
PedSpacingEnable=0
```

并且 **MixSets 必须同时放开**（`modloader\MixSets\MixSets.ini`）：

```ini
PedSpawnOnScr    = 300
PedSpawnOffScr   = 300
PedDespawnOnScr  = 350
PedDespawnOffScr = 350   ; ← 最关键：视野外的淘汰距离，默认只有 54.5
PedDrawDist      = 300   ; ← 不放开的话人存在但你看不见
```

> 原版的淘汰是"视野内 / 视野外"两套距离。只改 `OnScr` 那一套是没用的：你在背后生成的人命中的是 `OffScr`（默认 54.5 米），一生成就被删。

---

## ini 完整参考

### `[General]`

| 键 | 默认 | 说明 |
|---|---|---|
| `Hud` | 1 | 左上角实时计数（1=开） |
| `LogIntervalMs` | 1000 | 日志采样间隔（毫秒） |

### `[Spawner]`

| 键 | 默认 | 说明 |
|---|---|---|
| `Enable` | 1 | 补人生成器总开关 |
| `TargetMax` | 120 | 全图默认目标人数 |
| `PerSecond` | 12 | 每秒补多少人（**这是填充速度的主要旋钮**） |
| `BoostCalls` | 0 | 每帧额外调用几次游戏自己的人口更新（实验性，一般留 0） |
| `MinDistance` | 20 | 生成环带内径（米），太小会"当面刷人" |
| `MaxDistance` | 45 | 生成环带外径（米），**没有硬上限**，但受游戏淘汰距离限制 |

### `[Zones]`

`Zone0` ~ `Zone19`，对应 `CPopCycle` 的区域类型（HUD 上的 `zone=N` 就是它）。`-1` 表示使用 `TargetMax`。

### `[Gangs]`

| 键 | 默认 | 说明 |
|---|---|---|
| `Enable` | 0 | 在帮派区按势力比例补帮派成员（默认关闭） |
| `ShareOfTarget` | 0.25 | 帮派成员占生成量的比例 |
| `UseGamePlacer` | 0 | 1 = 改用游戏自己的 `PlaceGangMembers` |
| `KeepVanillaGangQuota` | 1 | 1 = 我们造的帮派路人不占原版帮派配额，原版帮派小队照常生成；0 = 计入配额（会挤掉原版帮派） |

> **为什么要 `KeepVanillaGangQuota`**：`CPopulation::AddPed` 会把 ped 记进人口账本，其中包含按帮派分类的计数器（`ms_nNumGang[10]`、`ms_nTotalGangPeds`）。原版生成器判断"这个区还要不要刷帮派"时，比的正是这些计数器与 popcycle 计算出的帮派配额。所以如果我们造的帮派路人被计入，原版一看配额已满，就不刷它自己的成群帮派了。
> 开启这一项后，插件在造完帮派 ped 时会调用 `UpdatePedCount(..., DECREASE)` 把计数退掉，原版帮派因此不受影响。
>
> **注意**：这只解决"不干扰原版"，**不解决**我们的帮派路人没有帮派行为——手工创建的帮派 ped 缺少原版帮派初始化（群体、帮派任务、决策器、关系表），只会"穿着帮派衣服逛街"，不挑衅、不扎堆聊天。想要行为正确的帮派，请把 `Enable` 设 0，让原版自己刷，再用 `TargetMax` / `PerSecond` 提高整体人口。

### `[Advanced]`

| 键 | 默认 | 说明 |
|---|---|---|
| `Wander` | 1 | 补出来的人是否走动 |
| `WarmupMs` | 5000 | 进游戏后前多少毫秒不生成（避免和初始人口打架） |
| `NodeCacheRadius` | 130 | 行人节点缓存半径，自动保证 ≥ `MaxDistance + 20` |
| `NodeCacheMaxNodes` | 6000 | 缓存节点数量上限（半径很大时要抬高） |
| `DumpPopcycle` | 0 | 1 = 启动时把 popcycle 的 480 项上限表写进日志 |
| `MaxPedsInUse` | 0 | >0 时直接写 `CPopulation::MaxNumberOfPedsInUse`（0=不碰） |
| `CountOurPeds` | 1 | 是否把补出来的人登记进游戏人口计数 |
| `UseAddPed` | 1 | **必须为 1**：用 `CPopulation::AddPed` 创建（AI 才正确） |
| `FadeMs` | 1 | 1 = 用原版 clump alpha 淡入，0 = 关闭 |
| `PedSpacingEnable` | 1 | 防重叠总开关 |
| `PedSpacing` | 1.3 | 与任何已有路人的最小水平距离（米） |
| `PedSpacingZ` | 2.0 | 高度容差：不同楼层的人不算重叠 |
| `Debug` | 0 | 1 = 输出每次生成的详细诊断 |

---

## 怎么做"更多"和"更远"

### 人更多

1. `TargetMax` 就是目标总数，直接调高；
2. `PerSecond` 决定多久填满——200 人配 30/s 要 7 秒，配 150/s 只要 1.3 秒；
3. 池子（OLA `Peds`）必须 ≥ 目标，否则到顶就不再生成。

### 人更远

1. 调大 `MaxDistance`（插件侧已无硬上限）；
2. 同步调大 `NodeCacheRadius`（自动跟随，也可手动设）；
3. 半径很大时抬高 `NodeCacheMaxNodes`（否则缓存被截断，某个方向可能一直没人生成）；
4. **MixSets 的五项距离必须同时放开**：`PedSpawnOnScr`、`PedSpawnOffScr`、`PedDespawnOnScr`、`PedDespawnOffScr`、`PedDrawDist`。

### 和原版路人共存（很重要）

插件补出来的路人和原版路人**共用同一本人口账本**（`ms_nTotalPeds`）。原版生成器每次要刷人前都会判断：

```
if (ms_nTotalPeds >= CPopulation::MaxNumberOfPedsInUse)  → 不刷
```

所以当插件把街上堆到 150–200 人时，这个计数器早就超过了默认的 25（或你设的旧值），**原版就会认为"这地方已经满了"，它自己的路人——包括成群的帮派、警察、毒贩——全都不再生成**。现象就是：街上人很多，但全是插件刷的，原版那批"有完整行为"的人反而变少了。

解决办法是把"上限"和"原版目标"一起抬高，给原版留出余量：

| 在哪里改 | 键 | 建议值 | 作用 |
|---|---|---|---|
| 本插件 `[Advanced]` | `MaxPedsInUse` | `400`（≥ 你的 `TargetMax` + 100） | 直接写 `CPopulation::MaxNumberOfPedsInUse`，抬高总上限 |
| MixSets | `PedPopulationMult` | `20`–`30` | 抬高 popcycle 目标，原版才"想要"刷更多人 |
| MixSets | `PedLimit` | `400`（与上面同值） | 等价于同一个变量；**它和本插件的 `MaxPedsInUse` 写的是同一处内存**，两边设成一样的值即可 |

举例：`TargetMax=200` 时，设 `MaxPedsInUse=400`、`PedPopulationMult=25`、`PedLimit=400`，原版就会在你补的 200 人之上继续刷它自己的那部分（帮派成群、警察巡逻都回来了）。

> 反过来，如果你**只想看插件刷的人**、不在意原版行为，就把 `MaxPedsInUse` 留在 0（不碰），原版自然会被挤掉。

### 常见失败现象对照

| 现象 | 原因 |
|---|---|
| 改了 `MaxDistance` 没反应 | 旧版本有 54 米硬上限；现在已移除，确认用的是新版 |
| 远处有人但看不见 | `PedDrawDist` 还是 60 |
| 生成后瞬间消失 | `PedDespawnOffScr` 还是 54.5 |
| 人数涨得慢 | `PerSecond` 太低，或目标太高 |
| 远处某个方向完全没人 | `NodeCacheMaxNodes` 截断，抬高它 |
| 卡在 20 上下不动 | 池子满了，或 `MaxPedsInUse` 太小 |
| 街上人很多，但原版帮派/警察不刷了 | 插件的人占满了人口账本；抬高 `MaxPedsInUse` + MixSets 的 `PedPopulationMult`/`PedLimit`（见"和原版路人共存"） |
| 开了 `[Gangs] Enable=1` 后原版成群帮派不刷了 | 我们的帮派 ped 占用了原版帮派配额；把 `KeepVanillaGangQuota` 设为 1 |
| 我们造的帮派路人不会挑衅 / 不扎堆 | 手工创建缺少原版帮派初始化；把 `[Gangs] Enable` 设为 0，让原版自己刷 |

---

## 原理

### 原版的三层限制

```
实际人数 = min(popcycle 每 zone/时段上限, CPopulation::MaxNumberOfPedsInUse)
```

且即便两层都抬高，生成速率仍会把人数压在 20 左右（实测目标 90、实际 22）。

### 插件的做法

1. 每 2 秒（或玩家移动超过 25 米）扫描 `ThePaths.m_pPathNodes`，缓存玩家周围的行人节点；
   - 每个区域的路点数组是"车辆节点在前、行人节点在后"，只用后段；
   - 跳过 `SwitchedOff` / `SwitchedOffOriginal` / `DontWanderHere` / `InteriorNode` / `WaterNode` / `RoadBlock`
2. 每秒按 `PerSecond` 补人，直到池占用达到目标；
3. 候选点检查：距离、高度差、防重叠、以及游戏自己的 `CPedPlacement::IsPositionClearForPed`；
4. 高度用原版公式：`FindGroundZFor3DCoord(x, y, z + K)` 再 `+ K`，`K` 取自 `0x858624`；
5. `CPopulation::AddPed(type, model, pos, wander)` 创建；
6. 模型只从游戏当前流送好的 8 个 ped 模型里挑，所以富人区刷富人、海滩刷游客，区域类型自动正确；
7. 淡入：`SetClumpAlpha(ped->m_pRwClump, 0)` 一次，之后引擎每帧 +0x10 拉满。

### 已确认的地址（1.0 US）

| 符号 | 地址 |
|---|---|
| `CPopulation::MaxNumberOfPedsInUse` | `0x8D2538`（默认 25） |
| `CPopulation::NumberOfPedsInUseInterior` | `0x8D253C`（默认 40） |
| `CPopulation::ms_nTotalPeds` | `0xC0EC28` |
| `CPopCycle::m_nMaxNumPeds` | `0xC0E798`（uchar[480]） |
| `CPopCycle::m_nCurrentZoneType` | `0xC0BC6C` |
| `CPopCycle::m_bCurrentZoneIsGangArea` | `0xC0BC5C` |
| `CPopCycle::m_pCurrZoneInfo` | `0xC0BC68` |
| `CPools::ms_pPedPool` | `0xB74490` |
| `CStreaming::ms_pedsLoaded` | `0x8E4C00` |
| `CPopulation::AddPed` | `0x612710` |
| `CPopulation::AddToPopulation` | `0x614720` |
| `CPedPlacement::FindZCoorForPed` | `0x616920` |
| `CPedPlacement::IsPositionClearForPed` | `0x616860` |
| `CVisibilityPlugins::SetClumpAlpha` | `0x732B00` |
| ped 原点离地常量 | `0x858624`（float） |

---

## 已知限制

- **不会坐下、不会看橱窗、不会凑堆聊天**：这些是地图 attractor（长椅、商店点）触发的行为，插件只在行人路径节点上放人并给普通行走任务，不经过 attractor 系统。想看到这类行为，只能用原版人口系统在吸引点生成的那部分路人。
- **室内不生效**：室内是 attractor 机制，空间也小，主动跳过。
- **没有 ped LOD**：把绘制距离拉远会成倍增加渲染量，帧数下降明显。
- **远距离依赖碰撞流送**：超过游戏流送范围的地方，地面查询会失败，那一片就没人。
- **同一时刻只有 8 种 ped 模型**：人多了脸会重复。
- **我们造的帮派路人没有帮派行为**：它们只是外观是帮派，不会挑衅、不会成群聊天；想要真正的帮派行为请把 `[Gangs] Enable` 设为 0，让原版自己刷。开启 `Enable=1` 时用 `KeepVanillaGangQuota=1`（默认）可以保证不挤掉原版帮派。
- 生成距离按**玩家**算，淘汰距离按**摄像机**算，所以身后的人比眼前更容易被回收。

---

## 构建

```bat
build.cmd
```

直接调用 MSVC（Visual Studio 2019+ 的 x86 工具链），链接 plugin-sdk 的 `Plugin_d.lib`。
需要先准备 plugin-sdk（含 safetyhook），默认路径 `B:/plugin-sdk-master`，在 `build.cmd` 里改。

产物：`output\SimpleDenserPeds.asi`（x86 DLL，约 1 MB）。

---

## 上传 GitHub 时提交哪些文件

**提交：**

```
src/main.cpp
build.cmd
CMakeLists.txt
README.md
.gitignore
```

**不要提交**（已在 `.gitignore` 里）：

```
build/                  编译中间产物（.obj）
output/                 编译结果 .asi（发 Release 附件更合适）
disasm.txt              126 MB 的反汇编导出，超过 GitHub 100 MB 单文件限制
*.log / SimpleDenserPeds.ini   运行时产物
```

> `Plugin_d.lib`、`plugin-sdk` 不要放进仓库，在 README 里写依赖即可。
> 如果要发布编译好的插件，用 GitHub Releases 附上 `SimpleDenserPeds.asi` + 一份示例 `SimpleDenserPeds.ini`。

# Known Issue:

即便设置成chance=100,情侣路人仍然很少

