# 雪地效果：第二步 — Blinn-Phong → PBR

> 留痕文档。对应 Cursor 计划「第二步 PBR 替换」。
> 对应总计划（[`02-雪地效果详细计划.md`](02-雪地效果详细计划.md)）**Phase 3**；在第一步已落地的平面+球体上只换光照模型。
> 前置：[`03-第一步-面片球体BlinnPhong.md`](03-第一步-面片球体BlinnPhong.md) 已完成。

## 目标

将片元光照从最简 **Blinn-Phong** 替换为 **Cook-Torrance metallic-roughness PBR**（金属度固定 0，偏高反照率白色雪），验证：

1. GGX NDF + Smith 几何项 + Fresnel-Schlick 在 OSG `osg::Program` 下可编译运行
2. 侧光下坡面/球体有明暗与**粗糙度可控的高光**（非 Blinn `pow` 瓣）
3. 平面与球体因 `uRoughness` 不同而高光形态可区分
4. `--capture` / F2 导出与 `SNOWGROUND_ROOT` 路径仍可用

为后续高度图 + Tessellation 打底；几何、Viewer 与 `captureFramebuffer` 导出钩子复用，PBR FS 在法线改为高度图差分后可继续沿用。

## 前提与边界

- 第一步已就绪：`src/main.cpp`、Blinn-Phong 着色器、可执行目标、PNG 导出
- 渲染约定不变：仅 OSG（`osg::Program` / Shader），不手写原始 GL
- **本步不做**：高度图、TCS/TES、球体拖拽、碰撞、压陷、纹理贴图、多文件模块拆分、IBL 环境贴图

## 目标场景

```mermaid
flowchart LR
  Viewer[osgViewer] --> Root[Group]
  Root --> Plane[Geode_Plane]
  Root --> Sphere[Geode_Sphere]
  Plane --> Prog[Program_PBR]
  Sphere --> Prog
  Prog --> Vert[pbr.vert]
  Prog --> Frag[pbr.frag]
  Viewer --> Capture[CaptureToImage]
  Capture --> PNG[PNG_file]
```

| 元素 | 约定 |
|------|------|
| 面片 | 沿用第一步：约 20m×20m，Y=0，法线 +Y；冷白 albedo |
| 球体 | 沿用第一步：半径 0.5m；略偏蓝 albedo，roughness 略低于平面以便对比 |
| 相机 | `TrackballManipulator`；抓图固定默认位姿 |
| 光照 | 单方向光（与第一步同方向便于对比）+ 常数/半球环境项 |
| BRDF | Cook-Torrance；`metallic=0`；线性计算 → Reinhard/简易 ACES → gamma 2.2 |
| 导出 | 沿用 `captureFramebuffer`；CLI `--capture` + F2 |

## 文件落地

| 路径 | 职责 |
|------|------|
| `shaders/pbr.vert` | MVP（`ftransform`）+ 眼空间位置/法线 |
| `shaders/pbr.frag` | Cook-Torrance PBR（眼空间）+ tone map + gamma |
| `src/main.cpp` | `loadPbrProgram` / `applyPbr`；`EyeSpaceLightCallback`；平面与球体分设 albedo、roughness |
| `shaders/blinn_phong.*` | 已删除（避免双轨） |
| `CMakeLists.txt` | 注释改为 PBR；链接目标不变 |

本步**不**拆 `SnowTerrain` / `SnowSphere` 等多文件模块。

## 实现要点

### 1. 现状锚点（复用）

- 几何：`createPlane` / `createSphere`
- 相机与抓图：`applyFixedDefaultCamera`、`captureFramebuffer`、`CaptureKeyHandler`
- `CameraPosUniformCallback` 继续更新 `uCameraPos`

### 2. Vertex

眼空间输出：`gl_ModelViewMatrix` → `vEyePos`，`gl_NormalMatrix * gl_Normal` → `vEyeNormal`，`ftransform()` 出裁剪坐标；保持 `#version 120` 与 OSG 3.6 兼容。
（不用 `osg_ModelMatrix`：该 uniform 在本工程未可靠注入，会导致法线被乘成 0。）

### 3. Fragment（线性空间，眼空间）

```text
N, L, V 眼空间单位化（V = normalize(-vEyePos)；L 来自 uLightDirEye）
H = normalize(L+V)
metallic = 0
F0 = mix(vec3(0.04), albedo, metallic)
D = GGX(N,H,roughness)
G = Smith-Schlick-GGX(N,V,L,roughness)
F = FresnelSchlick(max(V·H,0), F0)
specular = (D*G*F) / (4*N·V*N·L + eps)
kd = (1-F)*(1-metallic)
diffuse = kd * albedo / PI
Lo = (diffuse + specular) * lightColor * N·L
color = ambient * albedo * ao + Lo
→ exposure → Reinhard → gamma 2.2 → gl_FragColor
```

| Uniform | 约定 |
|---------|------|
| `uLightDirEye` | 世界空间太阳方向经 View 变到眼空间（与第一步同向） |
| `uLightColor` | 方向光颜色（略提亮以便 GGX 可读） |
| `uAmbient` | 常数 irradiance；非金属环境项 `ambient * albedo * ao` |
| `uAlbedo` | 平面 ~`(0.92, 0.94, 0.98)`；球体 ~`(0.70, 0.78, 0.95)` |
| `uRoughness` | 雪面 ~`0.65`；球体 ~`0.45` |
| `uMetallic` | `0.0` |
| `uAo` | `1.0` |

光照在**眼空间**计算（`gl_NormalMatrix` / `gl_ModelViewMatrix`），避免依赖未注入的 `osg_ModelMatrix`。去掉 `uShininess` / `uSpecular` / `uCameraPos`。

### 4. C++ 装配

```text
loadPbrProgram  → 读 pbr.vert / pbr.frag
applyPbr(ss, program, albedo, roughness)
  → setAttribute Program；写上表 uniforms
平面 / 球体分别 applyPbr（不同 albedo、roughness）
```

灯光方向与第一步保持一致，便于肉眼对比抓图。

## 验收标准

1. `cmake --preset x64-Debug` 能配置并编出 `SnowGround`
2. 运行后窗口显示 lit 矩形面片与 lit 球体；侧光下有明暗与 **GGX 高光**
3. 转动相机时高光随视线移动；球体与平面高光因 roughness 不同可区分
4. shader 路径经 `SNOWGROUND_ROOT` 可从任意工作目录启动
5. `SnowGround --capture <path.png>` 能写出可读 PNG，进程正常退出
6. 交互按键（F2）能把当前帧导出为 PNG

## 明确不做（本步）

- `GL_PATCHES` / TCS / TES / 高度图
- 球体拖拽、碰撞、压陷
- albedo / roughness 纹理贴图、IBL
- 多文件模块拆分

## 后续衔接

本步跑通后，按 [`02-雪地效果详细计划.md`](02-雪地效果详细计划.md) 把平面升级为 patch + 高度图 + Tessellation；PBR FS 可复用，仅在法线改为高度图邻域差分采样。几何、Viewer 与 **`captureFramebuffer` 导出钩子**继续复用。

## 状态

| 项 | 状态 |
|----|------|
| 计划留痕 | 已输出 |
| 实现代码 | 已落地 |
| 验收（`--capture`） | 已通过（`out/captures/pbr_step2.png`） |
