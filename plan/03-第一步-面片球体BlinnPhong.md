# 雪地效果：第一步 — 面片 + 球体 + 简易 Blinn-Phong

> 留痕文档。对应 Cursor 计划「面片球体BlinnPhong」。
> 对应总计划（[`02-雪地效果详细计划.md`](02-雪地效果详细计划.md)）Phase 1，并提前带上「可看见的 lit 几何」。
> **修订：** 渲染框架需支持将渲染结果导出为图片，便于后续自动化调试。

## 目标

在现有 CMake/OSG 脚手架上接入可执行程序：创建**矩形面片 + 一个球体**，使用**最简 Blinn-Phong** 着色器（单方向光），验证：

1. OSG Viewer 链接与运行
2. 自定义 `osg::Program` 加载 / 编译链路
3. `SNOWGROUND_ROOT` 资源路径（任意工作目录可启动）
4. **渲染结果导出图片**（调试用，支持命令行一次性抓图退出）

为后续高度图、Tessellation、PBR、拖拽与压陷打底；导出能力作为后续自动化回归的基础设施。

## 前提与边界

- 脚手架已就绪：根 `CMakeLists.txt`、`cmake/FetchOSG.cmake`、`CMakePresets.json`
- 渲染约定不变：仅 OSG（`osg::Program` / Shader），不手写原始 GL
- **本步不做**：高度图、Tessellation、PBR、球体拖拽、碰撞、压陷、多文件模块拆分、纹理贴图、像素级黄金图比对脚本（仅提供导出钩子）

## 目标场景

```mermaid
flowchart LR
  Viewer[osgViewer] --> Root[Group]
  Root --> Plane[Geode_Plane]
  Root --> Sphere[Geode_Sphere]
  Plane --> Prog[Program_BlinnPhong]
  Sphere --> Prog
  Prog --> Vert[blinn_phong.vert]
  Prog --> Frag[blinn_phong.frag]
  Viewer --> Capture[CaptureToImage]
  Capture --> PNG[PNG_file]
```

| 元素 | 约定 |
|------|------|
| 面片 | 约 20m×20m，中心原点，Y=0，法线 +Y；白色偏冷 albedo |
| 球体 | 半径约 0.5m，球心 y≈0.5（略贴面）；可略偏色以便区分 |
| 相机 | `TrackballManipulator`，初始看向原点；**抓图时使用固定相机位姿**（可复现） |
| 光照 | 单方向光（太阳）+ 常数环境项，全部经 uniform 传入 FS |
| 导出 | 将当前帧颜色缓冲写为 PNG；交互与 CLI 两条入口 |

## 文件落地

| 路径 | 职责 |
|------|------|
| `src/main.cpp` | 创建 Viewer、组装场景、挂 Program、资源路径、CLI 解析、`run()` / 抓图退出 |
| `src/FrameCapture.*`（可先内联在 `main.cpp`） | 调试导出：读回颜色缓冲并 `osgDB::writeImageFile` |
| `shaders/blinn_phong.vert` | MVP 变换；输出世界坐标、世界法线 |
| `shaders/blinn_phong.frag` | 最简 Blinn-Phong：ambient + diffuse + specular |
| `CMakeLists.txt` | `add_executable(SnowGround ...)`；链接 `osg osgDB osgViewer osgGA osgUtil`；定义 `SNOWGROUND_ROOT` |

本步**不**拆 `SnowTerrain` / `SnowSphere` 等多文件模块；若 `FrameCapture` 超过约 40 行再拆头/源文件，否则可先放在 `main.cpp`。

## 实现要点

### 1. CMake 接入可执行目标

- `add_executable(SnowGround src/main.cpp)`（若拆文件则一并列入）
- `target_link_libraries(SnowGround PRIVATE osg osgDB osgViewer osgGA osgUtil)`
- `target_compile_definitions(SnowGround PRIVATE SNOWGROUND_ROOT="${CMAKE_SOURCE_DIR}")`（Windows 路径转义或正斜杠）
- 可选：`VS_DEBUGGER_WORKING_DIRECTORY` 设为 `${CMAKE_SOURCE_DIR}`

### 2. 几何

- 平面：`osg::Geometry` 四顶点矩形；显式写 position + normal
- 球体：`osg::ShapeDrawable` + `osg::Sphere`；保证有法线供光照
- 两者共用同一 Program，用不同 `osg::Uniform`（如 `uAlbedo`）区分颜色

### 3. Blinn-Phong 着色器（刻意最简）

**Vertex：** `gl_Position = osg_ModelViewProjectionMatrix * position`；世界坐标与法线用 `osg_ModelMatrix` / 逆转置传出。

**Fragment：**

- `N`、`L`、`V`、`H = normalize(L+V)` 均为世界空间单位向量
- `color = ka*ambient + kd*albedo*max(N·L,0) + ks*pow(max(N·H,0), shininess)`
- uniforms：`uLightDir`、`uLightColor`、`uAmbient`、`uAlbedo`、`uShininess`、`uSpecular`
- GLSL 版本与 OSG 3.6 / 上下文对齐，优先兼容 OSG 常用写法

加载失败时打印路径并退出，避免黑屏无提示。

### 4. Viewer 最小装配

```text
main
  -> 解析 argv（可选 --capture <path>）
  -> NotifyLevel（便于看 shader 日志）
  -> root Group
  -> createPlane / createSphere + applyBlinnPhong(stateSet, albedo)
  -> Viewer + setSceneData + TrackballManipulator
  -> 固定默认相机位姿（便于抓图复现）
  -> realize
  -> 若 --capture：frame 数次 -> captureFramebuffer -> 写 PNG -> return 0
  -> 否则 run()；挂键盘抓图（如 F2）走同一导出函数
```

### 5. 渲染结果导出（调试 / 自动化）

统一出口函数（示意）：

```text
bool captureFramebuffer(osgViewer::Viewer& viewer, const std::string& path);
```

约定：

| 项 | 决策 |
|----|------|
| API | 单一 `captureFramebuffer`；交互与 CLI 都调用它 |
| 实现 | OSG：`osg::Image` + 从 `GraphicsContext` / Camera 读回颜色缓冲，再 `osgDB::writeImageFile`（PNG） |
| CLI | `SnowGround --capture <path.png>`：realize → 渲染稳定帧（建议 2～3 帧）→ 导出 → **立即退出**（进程码 0 成功 / 非 0 失败） |
| 交互 | 按键（如 **F2**）触发同函数，默认写到 `out/captures/frame_<timestamp>.png`（目录不存在则创建） |
| 相机 | 抓图前使用程序设定的**固定默认位姿**（CLI 路径不依赖用户拖拽）；交互路径导出「当前画面」 |
| 失败 | 写盘失败打印路径与原因，CLI 返回非 0 |

不在本步做无窗口 / 纯 offscreen 强制路径（Windows 上可先开窗口再抓）；若后续自动化需要无头，再加 `osgViewer::GraphicsWindow` 隐藏或 PBuffer，接口仍走 `captureFramebuffer`。

## 验收标准

1. `cmake --preset x64-Debug` 能配置并编出 `SnowGround`
2. 运行后窗口显示 lit 矩形面片与 lit 球体
3. 转动相机时明暗随法线与视线变化（可见高光或至少漫反射梯度）
4. shader 路径经 `SNOWGROUND_ROOT` 可从任意工作目录启动
5. **`SnowGround --capture <path.png>` 能写出可读 PNG，进程正常退出**
6. **交互按键（F2）能把当前帧导出为 PNG**

## 明确不做（本步）

- `GL_PATCHES` / TCS / TES / 高度图
- Cook-Torrance PBR
- 球体拖拽、碰撞、压陷
- 多文件模块拆分（除可选的 `FrameCapture`）、纹理贴图
- 黄金图 diff / CI 脚本（仅预留导出能力）

## 后续衔接

本步跑通后，下一步按 [`02-雪地效果详细计划.md`](02-雪地效果详细计划.md) 把平面升级为 patch + 高度图 + Tessellation，并把 FS 从 Blinn-Phong 换成 PBR；几何、Viewer 与 **`captureFramebuffer` 导出钩子**可复用，供后续自动化调试逐步挂测。

## 状态

| 项 | 状态 |
|----|------|
| 计划留痕 | 已输出（含渲染导出修订） |
| 实现代码 | 已落地；`x64-Debug` 已编过，`--capture` 可出 PNG |
