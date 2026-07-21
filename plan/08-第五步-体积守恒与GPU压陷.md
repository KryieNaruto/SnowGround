# 雪地效果：第五步 — 体积守恒压痕 + 积雪堆积 + GPU deform

> 留痕文档。对应 Cursor 计划「体积守恒与 GPU 压陷」。  
> 对应总计划（[`02-雪地效果详细计划.md`](02-雪地效果详细计划.md)）**Phase 6**。  
> 前置：[`07-第四步-碰撞与压痕.md`](07-第四步-碰撞与压痕.md) 已完成（CPU 球形截面压痕 + Y 支撑）。  
> **本步不含** Phase 7 打磨（模块大拆分、脏矩形极致优化、SSS）。

## 目标

在现有「可拖拽球体 + 持久压痕」上，让压痕的 **光影更像真雪被挤开**：

1. **体积守恒压痕**：压低接触区的同时，把挤出体积堆到环状 **rim（堤坝）** —— 几何补全后，侧光下自然出现坑壁暗部、堤顶亮边、更柔的沿口过渡  
2. **积雪堆积**：缓慢向高度图加雪（可优先填浅坑），旧痕明暗对比随时间变柔  
3. **GPU deform + FBO ping-pong**：把高度图演化迁到 GPU 双缓冲 pass，支撑每帧堆积/大范围写而不卡

> **定位：** 在现有凹痕上补 **挤起的 rim（体积守恒）**，让现有 PBR / 高度差分法线画出真实压痕光影（坑壁暗部、堤顶亮边、软边过渡）。

## 前提与边界

- 第四步已就绪：`src/main.cpp` 内 rest 高度球形 stamp、扫掠、Y 支撑、1024² `R32F` 高度图  
- 渲染约定不变：仅 OSG（`osg::Program` / Shader / `osg::Camera` FBO），不手写原始 GL  
- **默认演进：** 先 CPU 验证体积守恒观感 → 再加堆积 → 再迁 GPU deform  
- **本步不做：** IBL、真阴影贴图、完整 SSS、`SnowTerrain` 多文件大拆分（可薄封装 deform pass）

## 为何先做体积守恒（光影因果）

当前截图里压痕「看起来假」，主因往往是 **光影线索不全**，而不是 PBR 公式错了：

| 缺的光影 | 几何原因 | 本步怎么补 |
|----------|----------|------------|
| 坑壁连续明暗 | 沿口无缓坡 / 无 rim，法线突变 | 环状堆边 → 连续 \(\partial h\) |
| 坑底遮挡感 | 无堤坝围住凹处 | rim 抬高后差分法线 + 可选后期 AO |
| 堤顶窄条亮边 | 无可照亮的隆起坡面 | 堆边朝光侧自然出高光 |
| 软边过渡 | 只有压低 soft | 环核 smoothstep + 守恒分摊 |
| 痕迹随时间变柔 | 高度场不再演化 | 积雪堆积 |

**结论：** 体积守恒 = 真实压痕的几何；光影改善是其结果。

---

## 白话：GPU deform / FBO ping-pong 是什么

### GPU deform（GPU 形变）

高度图是一张「每个格子多厚雪」的纹理。第四步在 **CPU** 上改这些格子再 `dirty()` 上传。

**GPU deform** = 画一个覆盖雪地 UV 的全屏三角形（或球附近小矩形），在 **fragment shader** 里读「旧高度」，按公式写出「新高度」到另一张纹理。压低、堆边、落雪都可以写在同一个 shader 里。

### FBO ping-pong（帧缓冲乒乓）

GPU **不能**安全地对同一张纹理同时采样又写入。做法是准备 **A、B 两张**高度图：

```text
帧 N  : 读 A → deform shader → 写 B；雪地 TES / 碰撞读 B
帧 N+1: 读 B → deform shader → 写 A；雪地 TES / 碰撞读 A
```

OSG 里通常用 `osg::Camera`（`PRE_RENDER`）+ `osg::FrameBufferObject` 挂 R32F/R16F 颜色附件，每帧交换「当前读 / 当前写」指针。

---

## 目标架构

```mermaid
flowchart TB
  Drag[SphereDragHandler]
  Params[StampUniforms]
  Acc[AccumulateRate]
  subgraph deform [DeformPass]
    ReadH[Height_Read]
    WriteH[Height_Write]
    FS[deform_frag]
    ReadH --> FS
    Params --> FS
    Acc --> FS
    FS --> WriteH
  end
  Tess[snow_TES]
  PBR[snow_FS_PBR]
  Collide[Y_support_sample]
  Drag --> Params
  WriteH -->|swap_ping_pong| ReadH
  WriteH --> Tess
  WriteH --> Collide
  Tess --> PBR
```

**数据主轴：** 双缓冲高度图；deform pass 是唯一写者；碰撞与渲染只读「当前权威」那一张。

---

## 分三小步实现（建议顺序）

### 小步 A — CPU 体积守恒 stamp（先出光影）

扩展现有 `stampHeightPit`（或抽 `stampHeightConserve`）：

1. 对接触盘内每个 texel，算压低量 \(\delta^- = \max(0, h_{\mathrm{old}} - h_{\mathrm{target}})\)  
2. 积分挤出体积 \(V = \sum \delta^- \cdot A_{\mathrm{texel}}\)（世界面积）  
3. 在环带 \(r \in [R_{\mathrm{inner}}, R_{\mathrm{outer}}]\) 用平滑权重 \(w(d)\) 把 \(V\) 分摊为 \(\delta^+\)  
4. 写回：`h' = clamp(h - δ⁻ + δ⁺, h_min, h_max)`  
5. 扫掠路径沿用第四步 `kStampStep`

| 常量 | 建议起点 | 含义 |
|------|----------|------|
| `kRimInner` | `≈ radius` | 堆边环内半径 |
| `kRimOuter` | `≈ radius + 1.5×margin` | 堆边环外半径 |
| `kConserveRatio` | `0.85–1.0` | 守恒比例（略 <1 可模拟压实流失） |
| `kMaxRimLift` | `数厘米` | 单次/累计堆高上限，防尖刺 |

**验收观感：** 侧光下凹痕有堤坝；坑壁更暗、沿口有亮边；不再像刀切硬洞。

### 小步 B — 积雪堆积

每帧（或固定间隔）对高度图施加 \(\Delta h_{\mathrm{snow}} > 0\)：

- **均匀落雪：** 全局 `h += rate * dt`，钳制最大雪厚  
- **优先填坑（推荐）：** `h += rate * dt * fillWeight`，凹于 rest / 邻域均值处权重大  

可先 CPU 全图或脏区；迁 GPU 后并入 deform pass 的 `uSnowRate` / `uDt`。

**验收观感：** 静止数十秒后旧痕变浅，明暗对比变柔；新拖仍清晰。

### 小步 C — GPU deform + FBO ping-pong

| 路径 | 职责 |
|------|------|
| `shaders/deform.vert` | 全屏三角 / NDC quad，输出 UV |
| `shaders/deform.frag` | 采样 `uHeightRead`；按球 UV/半径做守恒 stamp；加堆积；写出 `h'` |
| `src/main.cpp`（或薄封装） | 两张 `Texture2D` + PRE_RENDER `Camera`；每帧 swap；雪地 Program 绑 write 结果 |

Uniform 建议：`uSphereXZ`、`uSphereY`、`uRadius`、`uSink`、`uRim*`、`uConserveRatio`、`uSnowRate`、`uDt`、`uDoStamp`（本帧是否接触）。

碰撞采样：

- **过渡期：** GPU 写完后可选 `glReadPixels` / `Image` 回读脏区（仅调试）  
- **正式：** 碰撞改为采样当前权威纹理的 CPU 镜像，或接受「渲染用 GPU、支撑用上一帧 CPU 缓存」并每 N 帧同步一次——优先保证视觉；支撑略滞后可接受时再简化

**验收：** 拖拽流畅；连续压痕 + rim；开启堆积后高度持续演化；无读写同一纹理花屏。

---

## 文件落地（预期）

| 路径 | 职责 |
|------|------|
| [`src/main.cpp`](../src/main.cpp) | 守恒 stamp → 堆积 → deform Camera / ping-pong 装配 |
| `shaders/deform.vert` / `deform.frag` | GPU 高度演化（小步 C） |
| [`shaders/snow.*`](../shaders/snow.frag) | 原则上不改；自动吃新高度场光影 |
| `CMakeLists.txt` | 复制 deform shaders；注释改为第五步 |

## 验收标准

1. 压痕周边可见 **rim**；侧光下坑壁暗部与堤顶亮边可读  
2. 沿口明暗过渡较第四步更柔，不呈刀切硬洞  
3. 开启堆积后，旧痕随时间变浅（对比变弱）  
4. GPU ping-pong 路径下拖拽仍流畅，无同纹理读写花屏  
5. 球 Y 支撑仍合理；`--capture` / F2 可用；建议输出 `out/captures/step5_rim.png`

## 明确不做（本步）

- 阴影贴图 / 全屏 SSAO 作为主方案（几何 rim 优先）  
- IBL、SSS、各向异性闪光  
- Phase 7 工程大拆分与文档大改  

## 风险与对策

| 风险 | 对策 |
|------|------|
| 堆边过尖闪烁 | 加宽环带、smoothstep、`kMaxRimLift` |
| 越压越高 / 丢雪 | 显式积分 \(V\) 再分摊；`kConserveRatio` |
| ping-pong 绑错纹理 | 单帧内写完再 swap；TES 只绑 read 权威 |
| 碰撞与 GPU 高度不一致 | 权威单一来源；或低频回读脏区 |
| 全屏 deform 浪费 | 球周围 UV 局部 quad + scissor |

## 后续衔接

本步完成后进入 [`02-雪地效果详细计划.md`](02-雪地效果详细计划.md) **Phase 7**：脏区/分辨率/UI、可选接触 AO、`docs/architecture.md`。

## 状态

| 项 | 状态 |
|----|------|
| 计划留痕 | **已输出**（本文档） |
| 实现代码 | **已完成**（CPU 体积守恒 stamp + 积雪堆积 + GPU deform ping-pong） |
| Debug 构建 / 验收图 | **已完成**（`out/captures/step5_rim.png`） |
