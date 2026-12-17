# Tonemap 系统架构设计

本文档定义 **Tonemap** 的三层跨平台架构、模块职责边界、并发线程模型与内存/显存资源管理策略。

---

## 1. 设计原则

1. **双语言栈克制原则**：全项目仅使用 **C++20**（计算与宿主）和 **TypeScript/WebGL2**（界面与渲染），禁止引入第三种宿主语言或重型运行时。
2. **数据面与控制面彻底分离**：DSP 引擎只生产无色板的 16-bit 原始 dB 瓦片数据；一切颜色映射、动态范围调节（Tone Mapping）、频率轴重采样、十字准星读数全部在前端完成，高频 UI 交互 **零 IPC 开销**。
3. **地图式按需计算（Tile Pyramid LOD）**：不把整首音频一次性按最高密度算死，而是按需并发生成当前视口所需精度的瓦片，保证大文件（如 2 小时 192kHz 母带）毫秒级开屏与无限高清放大。
4. **Core 层零平台依赖**：`core/` 必须能脱离 GUI 独立编译成静态库及命令行测试工具（`tonemap-cli`），方便单测与 CI 基准压测。

---

## 2. 三层架构与职责边界

```text
+-------------------------------------------------------------------+
| Layer 3: web/ (TypeScript + Vite + WebGL2)                        |
| - 地图式无限缩放/平移交互引擎 (Viewport Controller)                 |
| - WebGL2 渲染管线 (RG8 纹理图集 + 1D LUT + ToneMap Shader)         |
| - 实时十字准星 HUD、2D 频谱断面图、A/B 对比视图、主题与参数面板      |
+-----------------------------^-------------------+-----------------+
  tonemap://tile/* (二进制)    |                   | RPC (JSON)
+-----------------------------+-------------------v-----------------+
| Layer 2: host/ (C++20 + CHOC/Saucer 原生 WebView 薄壳)            |
| - 三端原生窗口与 HiDPI 适配 (Win WebView2 / macOS WKWebView / GTK) |
| - 截获原生文件拖拽绝对路径 & 系统打开/保存对话框                    |
| - 路由 tonemap:// 自定义协议请求 & 桥接 JSON-RPC 到 Core           |
+-----------------------------^-------------------+-----------------+
                              | C++ 进程内函数调用  |
+-----------------------------+-------------------v-----------------+
| Layer 1: core/ (纯标准 C++20 静态库 `tonemap_core`)                |
| - AudioDecoder: FFmpeg 解码、音轨元数据、快速 Seek 与分块 PCM 缓存  |
| - TileEngine: 多线程 STFT / FFTW3(PocketFFT) 瓦片金字塔生成器       |
| - AudioMetrics: 后台流式计算 LUFS / True Peak / DR / Clipping      |
| - PlaybackEngine: miniaudio 低延迟播放、A-B 循环、带通频段独听      |
+-------------------------------------------------------------------+
```

### 2.1 `core/` — 纯 C++20 音频与 DSP 引擎
- **输入**：本地文件路径、视口瓦片坐标请求 `(doc_id, generation_id, lod, tile_x, params)`、播放控制指令。
- **输出**：结构化元信息、16-bit 量化原始 dB 二进制瓦片缓冲、后台体检指标、同步时钟锚点。
- **第三方依赖**：
  - `FFmpeg` (`libavformat`, `libavcodec`, `libswresample`, `libavutil`)：全格式音频与容器解码。
  - `FFTW3`（主选，GPL v3 完美兼容，SIMD 极致性能）或 `PocketFFT`（备选/无外置依赖回退）。
  - `miniaudio`：单头文件跨平台音频输出（WASAPI / CoreAudio / PipeWire / PulseAudio / ALSA）。

### 2.2 `host/` — 跨平台原生 WebView 薄壳
- **严禁包含任何 DSP 或业务状态逻辑**，代码量应控制在极薄范围内。
- **关键职责**：
  1. 封装三端 WebView 宿主（推荐 `CHOC` 或 `Saucer`），Release 模式从内嵌资源加载 `web/dist`，Debug 模式支持直连 Vite Dev Server (`http://localhost:5173`) 实现前端秒级热更新。
  2. 注册跨平台自定义协议 `tonemap://`，将瓦片拉取请求零网络栈转发给 `core::TileEngine`。
  3. 监听系统原生拖放事件（Win32 `WM_DROPFILES` / macOS `NSDraggingDestination` / GTK `drag-data-received`），获取真实磁盘路径并推送 `file.dropped` 事件到前端（绕过浏览器安全沙箱隐藏路径的限制）。

### 2.3 `web/` — 现代交互前端与 WebGL2 渲染器
- **渲染核心**：独立于 UI 框架的纯 TypeScript `WebGL2` 引擎（`web/src/renderer/`），避免 React/Vue 等虚拟 DOM 调度干扰 60/120fps 渲染循环。
- **状态分工**：
  - 高频状态（视口 `tStart/tEnd/fMin/fMax`、游标位置、Tone Mapping 滑块值）：由 `Renderer` 持有并在 `requestAnimationFrame` 中直驱 GPU Uniform，不触发 UI 框架全量重渲染。
  - 低频状态（打开的文件列表、FFT 参数预设、色板选择、侧边栏面板开关）：由前端轻量 UI 层管理。

---

## 3. 并发与线程模型

```text
[UI / Host 主线程]
  ├── 系统消息循环 & WebView 宿主回调（绝不阻塞 > 2ms）
  └── 仅负责派发 RPC 与分发异步回调结果

[Core 后台工作线程池 (std::jthread / ThreadPool, N = hardware_concurrency - 1)]
  ├── 高优先级队列：当前视口可见瓦片 (Tile Compute Jobs)
  │     └── 绑定 generation_id + atomic CancellationToken，过期立即中止
  ├── 中优先级队列：音频顺序预解码 & 分块 PCM 缓存构建
  └── 低优先级队列：全曲后台体检（LUFS / True Peak / 峰值频谱包络）

[Audio 实时回调线程 (miniaudio 独占高优先级线程)]
  └── 严禁锁竞争、严禁堆内存分配 (malloc/new)、严禁磁盘 I/O
      通过无锁 SPSC RingBuffer 消费解码线程预喂入的 PCM，并内置实时双二阶带通滤波器（用于频段独听）
```

---

## 4. 内存与显存生命周期管理（LRU）

大音频文件（例如 2 小时 24-bit/192kHz 立体声 PCM 约 8.3 GB）严禁全量常驻内存：

1. **PCM 分块缓存（Core 内存预算默认 ≤ 512 MB）**：
   - 将解码后的 `float32` 平面声道 PCM 按固定时长分块（例如每块 `10 秒`），用 LRU 缓存管理。
   - 常规 3~10 分钟歌曲可完整驻留内存，实现任意缩放瞬时重算；超长音频按需利用 FFmpeg 索引表精准 Seek 局部解码。
2. **瓦片结果缓存（Core 内存预算默认 ≤ 128 MB）**：
   - Key = `(doc_id, channel_mode, fft_config_hash, lod, tile_x)`。
   - 切换色板、调节 Floor/Ceiling/Gamma、切换线性/对数坐标轴均 **不改变 Key**，缓存 100% 命中。
3. **GPU 纹理图集（WebGL2 显存预算默认 ≤ 192 MB）**：
   - 前端维护固定上限的瓦片纹理 LRU 池；缩放离开旧层级后保留最近访问瓦片，超限时淘汰最久未用瓦片，并主动调用 `gl.deleteTexture` 防止显存泄漏。
   - 前端同时为每个在屏瓦片保留轻量 `Uint16Array` 副本，用于鼠标十字准星毫秒级读取精确 dBFS 值及 2D 实时断面图，总占用仅几 MB。

---

## 5. 跨平台打包与分发目标

| 平台 | WebView 后端 | 音频后端 | 产物格式 |
| :--- | :--- | :--- | :--- |
| Windows 10/11 (x64/arm64) | Edge WebView2 | WASAPI (`miniaudio`) | 便携 `.zip` / `.msi` 安装包 |
| macOS 12+ (Apple Silicon / Intel) | WKWebView | CoreAudio (`miniaudio`) | Universal `.app` / `.dmg` |
| Ubuntu 22.04+ / Linux (x64) | WebKitGTK 4.1 | PipeWire / PulseAudio / ALSA | `.deb` / `AppImage` |
