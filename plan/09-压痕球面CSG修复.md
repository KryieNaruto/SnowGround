# 雪地效果：压痕球面 CSG 修复

> 留痕文档。对应 Cursor 计划「球面压痕修复」。  
> 对应总计划（[`02-雪地效果详细计划.md`](02-雪地效果详细计划.md)）Phase 5/6 压痕外形修正。  
> 前置：[`07-第四步-碰撞与压痕.md`](07-第四步-碰撞与压痕.md)、[`08-第五步-体积守恒与GPU压陷.md`](08-第五步-体积守恒与GPU压陷.md) 已完成。  
> **本步不含** 任意网格 SDF、拆除体积守恒 / GPU ping-pong、Phase 7 大拆分、接触 AO / SSS。

## 目标

把「二维圆盘 stamp」压痕改为按 **球体三维外形** 切入高度图（CSG），使：

1. **静止压痕** = 球下半球与雪面求交的 **球面碗**（截面圆弧，非竖壁圆筒）
2. **拖拽轨迹** = **扫掠球 CSG**（胶囊投影）：沟底圆弧，宽度随陷入深度变化，而非等宽圆柱沟
3. **体积守恒 rim** 仍保留，但堆边环带贴在 **几何接触轮廓** 外侧，不再按 stamp 圆盘外环硬套
4. CPU 碰撞镜像与 GPU deform 使用 **同一套 CSG 公式**

> **定位：** 去掉「圆戳 stamp」语义，压痕外形 = 物体（当前为球）与高度场的布尔下限。光影改善随碗状法线自然跟上。

## 前提与边界

- Phase 6 已就绪：`stampHeightConserve` / `computeStampExcavation`、体积守恒 rim、积雪堆积、GPU deform ping-pong（[`src/main.cpp`](../src/main.cpp)、[`shaders/deform.frag`](../shaders/deform.frag)）
- 场景仍是 **一块雪地 + 一个球** → 本步只做球体 CSG，不为任意网格/盒体做 SDF
- 渲染约定不变：仅 OSG（`osg::Program` / Shader / FBO），不手写原始 GL
- **保留：** rest 高度锚定、体积守恒、GPU ping-pong、Y 支撑、扫掠连续痕迹（语义改为 CSG）

## 问题诊断（为何像圆柱）

当前实现名义上有 `cy - sqrt(r² - d²)`，但整体仍是 **二维圆盘 stamp**：

| 现状 | 观感后果 |
|------|----------|
| `R = radius + kStampMargin` 圆盘 + `smoothstep` 软边 | 外形被盘核主导，坑沿像圆戳 |
| `d > r` 时 `ySphere` 退回 `restH` | 软边区不是球面，截面偏竖壁/平沿 |
| 拖拽按 `kStampStep` 离散多次 stamp | 轨迹读成 **等宽圆柱沟** |
| rim 固定在 `kSphereRadius + margin` 外环 | 进一步强化「圆戳」轮廓 |

总计划 Phase 5 本意是球形截面；实现上停留在 stamp 核。本次改为 **物体外形 CSG**。

```mermaid
flowchart LR
  subgraph before [Current]
    Disk[DiskStamp2D]
    Soft[SoftMargin]
    Sweep[DiscreteStamps]
    Disk --> Soft --> Sweep
    Sweep --> CylGroove[CylinderLikeGroove]
  end
  subgraph after [Target]
    SphereCSG[SphereLowerSurface]
    Soft3D[SoftBy3DDistance]
    Capsule[SweptSphereCSG]
    SphereCSG --> Soft3D --> Capsule
    Capsule --> BowlTrail[SphericalBowlTrail]
  end
```

## 核心算法（替换 stamp 核）

对 texel 世界坐标 `(wx, wz)`、球心 `(cx, cy, cz)`、半径 `r`：

1. `d² = (wx-cx)² + (wz-cz)²`；若 `d² >= r²` 则不压低（可选极窄 3D soft）。
2. 球下表面：`ySurf = cy - sqrt(r² - d²)`。
3. `h' = min(h, max(kMinSnowHeight, ySurf))`。
4. 软边（可选、很窄）：用三维距离 `length((wx,h,wz) - center) - r` 做 `smoothstep`。  
   **禁止**再用 `R = r + kStampMargin` 的二维盘软边作为主外形。

### 球心 Y（锁定）

继续相对未变形 rest 锚定，避免球贴在已挖面上时 CSG 挖不动：

```text
cy = restH(cx, cz) + r - sink
```

与现有 `kSphereSink` 一致；去掉圆盘 margin 主导外形。

### 几何接触半径（rim 重绑）

\[
R_{\mathrm{contact}} = \sqrt{2 r \cdot \mathrm{sink} - \mathrm{sink}^2}
\]

- `rInner = R_contact`
- `rOuter = R_contact + bermWidth`（原 berm 宽度量级可复用，例如 ~0.35 m）
- `rimWeight` / 体积积分 \(\sum \delta^- \cdot A\) 再按环权重点分摊 → **公式复用，只改半径来源**

### 扫掠（替换离散圆戳）

路径段 `(p0 → p1)`：

- 对脏区内每个 texel，取到线段的最近点，在该点球心处做一次球面 CSG（扫掠球 = 胶囊）
- 可仍按 `kStampStep` 子步，但每步是 **同一 CSG 公式**，不再叠加「圆盘 stamp」语义
- Handler 的 `stampSweep` / `stampAt` 可保留函数名，语义改为 CSG

## 目标架构

```mermaid
flowchart TB
  Drag[SphereDragHandler]
  Rest[restHeight]
  CSG[SphereOrSweptCSG]
  Rim[RimFromR_contact]
  CPU[CPU_height_mirror]
  GPU[deform_frag_ping_pong]
  Tess[snow_TES_FS]
  Drag -->|XZ_path| CSG
  Rest -->|anchor_cy| CSG
  CSG --> Rim
  CSG --> CPU
  CSG -->|dry_run_V_W| GPU
  Rim --> CPU
  Rim --> GPU
  CPU --> Tess
  GPU --> Tess
```

**数据主轴：** 压低量由球下表面 CSG 决定；rim 贴接触轮廓；deform pass 与 CPU 镜像同源。

## 文件落地

| 路径 | 职责 |
|------|------|
| [`src/main.cpp`](../src/main.cpp) | `sphereLowerY` / `carveSphereCSG` / 扫掠球；改写 `stampHeightConserve`、`computeStampExcavation`、`stampSweep`；rim 绑 `R_contact`；弱化/删除 `kStampMargin` 外形角色 |
| [`shaders/deform.frag`](../shaders/deform.frag) | 与 CPU 对齐的球面 CSG + 新 rim；去掉二维 soft disk |
| `HeightDeformPass`（同 `main.cpp`） | uniforms：弱化 `uStampMargin`；`uContactRadius` 或由 `r,sink` 在 shader 内推导 |
| [`shaders/snow.*`](../shaders/snow.frag) | **原则上不改**（差分法线自动吃新凹坑） |
| 本文档 | 修复留痕 |
| [`README.md`](README.md) | 登记本步状态 |

## 实现步骤

1. **抽公共 CSG 核（CPU）**  
   `sphereLowerY(...)` → optional `ySurf`；`carveSphereCSG`：局部 AABB 内 `h = min(h, ySurf)`，积分 `δ⁻`。

2. **扫掠**  
   `carveSweptSphere(p0, p1, ...)`：脏区 texel 投影到线段再 CSG；Handler 改调此核。

3. **Rim 重绑**  
   运行时算 `R_contact`；更新 rim 内外径；坑内跳过堆边逻辑保留。

4. **GPU 对齐**  
   `deform.frag` 同步；CPU dry-run 继续喂 `uExcavatedVolume` / `uRimWeightSum`。

5. **验收抓图**  
   建议输出 `out/captures/step6_sphere_csg.png`。

## 验收标准

1. 静止球：俯视/侧视凹坑为 **碗状圆弧壁**，非竖筒  
2. 拖拽：沟底圆弧；痕迹宽度 ≈ `R_contact`，而非 `r + margin` 圆戳  
3. 坑外仍可见 rim；侧光下坑壁/堤顶明暗可读  
4. 球 Y 支撑仍合理；`--capture` / F2 可用  
5. CPU 与 GPU 压痕外形一致，无花屏

## 明确不做（本步）

- 任意网格 / 盒体 SDF 压痕  
- 拆除体积守恒或 GPU deform / ping-pong  
- Phase 7 工程大拆分（`SnowTerrain` / `HeightStamp` 多文件）  
- 接触 AO / SSS / IBL / 阴影贴图  

## 风险与对策

| 风险 | 对策 |
|------|------|
| 球贴面后挖不动 | 保持 rest 锚定 `cy = restH + r - sink` |
| 扫掠 texel 投影漏挖 | AABB 覆盖胶囊半径；子步上限防卡 |
| rim 与碗沿重叠 | `R_contact` 与碗沿对齐；坑内 `oldH < rest - eps` 跳过堆边 |
| CPU/GPU 不一致 | 公式与常量单一来源；同帧 dry-run 喂 volume |
| 去掉 soft disk 后沿口过硬 | 仅用极窄 3D 距离 soft，或依赖 rim 坡面过渡 |

## 后续衔接

本步完成后，总计划剩余主线以 **光影打磨** 为主（见 [`10-第六步-光影补全.md`](10-第六步-光影补全.md)：半球环境、接触 AO、侧光可读性）。压痕外形不再阻塞光影可读性。

## 状态

| 项 | 状态 |
|----|------|
| 计划留痕 | **已输出**（本文档） |
| 实现代码 | **已落地**（`sphereLowerY` / `carveSphereTarget` / `stampHeightConserveSwept`；rim 绑 `R_contact`；`deform.frag` 对齐） |
| Debug 构建 / 验收图 | **已完成**（`out/captures/step6_sphere_csg.png`） |

## 实现摘要（2026-07-21）

- 去掉 `kStampMargin` 二维盘软边；压低仅在球水平投影盘内做 `ySurf = cy - sqrt(r² - d²)` CSG
- `cy = restH + r - sink` 保持 rest 锚定
- rim：`rInner = R_contact`，`rOuter = R_contact + kBermWidth`
- 拖拽：`stampSweep` → 扫掠球（线段最近点 CSG）；点 stamp 仍走 GPU deform + CPU dry-run
- 抓图：`R_contact≈0.414`，`delta≈0.22 m`，rim lift 达 `kMaxRimLift`

下一步：[`10-第六步-光影补全.md`](10-第六步-光影补全.md)
