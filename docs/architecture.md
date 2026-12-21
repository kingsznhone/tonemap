# Tonemap 系统架构设计

本文档记录 **Tonemap** 实际落地的三层跨平台架构、线程模型、资源 LRU 生命周期、统一版本控制与打包分发方案。

---

## 1. 设计原则

1. **双语言栈克制原则**：全项目仅使用 **C++20**（计算与宿主）和 **TypeScript / WebGL2 / Svelte 5**（渲染与界面），零 Electron 运行时体积包袱。
2. **数据面与控制面彻底分离**：DSP 引擎仅产出 16-bit 原始 dBFS（`TMT1`）或带声像分量的（`TMT2`）二进制瓦片，以及示波器采样包（`TMS1`）；色调映射、频率轴重采样、十字准星、泛音标尺、测量尺 HUD 全部在前端零 IPC 完成。
3. **地图式按需计算（Tile Pyramid LOD）**：时间轴按 2× 分级构建瓦片金字塔，并引入施密特触发迟滞（Hysteresis）彻底消除边界 LOD 抖动。
4. **Core 层零平台依赖**：`core/` 不含任何 OS 头文件，可独立编译为 `tonemap_core` 静态库、`tonemap` CLI 与 `tonemap_core_tests`（Windows / macOS / Linux 全平台通过）。

---

## 2. 三层架构与职责边界

```text
+-----------------------------------------------------------------------+
| Layer 3: web/ (TypeScript + WebGL2 + Svelte 5 + Tailwind CSS v4)      |
| - web/src/renderer/: 纯 TS 渲染内核（零框架依赖，rAF 零 GC 热路径）    |
|   SpectrogramRenderer · WebGLLayer · TileManager · OverlayLayer ·       |
|   SliceLayer · OverviewStripLayer · Viewport · InputController        |
| - web/src/ui/: 响应式组件（Toolbar · Inspector · SlicePane ·            |
|   Vectorscope · AudioHealthCard · AboutDialog · LanguageMenu 等）       |
| - web/src/i18n/: 8 语种模块化本地化（自动匹配系统语言，默认回退英语）   |
+-------------------------------^-----------------------+---------------+
  tonemap://app|tile|scope/*    | (TMT1/TMT2/TMS1)      | JSON-RPC
+-------------------------------+-----------------------v---------------+
| Layer 2: host/ (C++20 桌面宿主 `tonemap-gui` + 内嵌 web/dist 资源)      |
| - Win32 + Edge WebView2 (已实现): HiDPI 居中、深色标题栏、强制 sRGB     |
| - 拦截 tonemap://app|tile|scope/* 自定义协议、原生拖放与外部链接跳转    |
| - macOS (WKWebView) / Linux (WebKitGTK) 宿主接口预留于 platform_host  |
+-------------------------------^-----------------------+---------------+
                                | C++ 进程内直接调用     |
+-------------------------------+-----------------------v---------------+
| Layer 1: core/ (`tonemap_core` 静态库 + `tonemap` CLI + `libpng`)     |
| - AudioDecoder: FFmpeg 顺序+独立持久 Seek 解码、稀疏直读与 PCM LRU    |
| - Engine / dsp: Vulkan Compute (volk+VkFFT+8 GLSL) -> CPU FFTW3 兜底  |
|   四引擎 28 级瓦片金字塔（2D 重分配 / SSWT / VQT / MultiRes / STFT）  |
| - compute_audio_metrics: 单趟 LUFS/TP/DR/波形/短期LUFS/Side/削波/无损 |
| - PlaybackEngine: miniaudio 低延迟播放、Epoch 预填防回跳、带通独听    |
+-----------------------------------------------------------------------+
```

---

## 3. 并发与线程模型

- **Host / UI 主线程**：仅处理 Win32 消息循环、WebView2 回调与异步结果派发，不执行重计算。
- **Core 工作线程池 + Vulkan Compute 调度器**：
  - 线程池大小钳位在 `[2, 6]`（半数逻辑核），并行完成 PCM 解码、取消检查与 LUT 准备，再进入受 `submit_mutex_` 串行保护的 Vulkan Compute 提交阶段（单块瓦片仅需 `0.8–5 ms`，支持 `viewport.setActiveTiles` 实时中止跨缩放跳过的过期瓦片）；
  - `VulkanComputeEngine` 启动时通过 `volk` 懒加载动态探测硬件 GPU（**原生独显 → 原生核显 → CPU FFTW3 兜底**，严格拒绝软渲染/Dozen 转译层），遇到 `VK_ERROR_DEVICE_LOST`、显存不足或超长音频 `> 4M` 样本稀疏粗概览瓦片时自动无缝回退 CPU；
  - `AudioDecoder` 维护独立的持久化随机 Seek 上下文（`seek_mutex_`），不与低优先级后台全曲体检线程（`decode_mutex_`）互相阻塞。
- **Audio 实时回调线程（`miniaudio`）**：通过带单调 `seek_epoch` 标记的无锁 SPSC 环形缓冲区读取解码线程预填的 PCM；`play()` / `seek()` 先等待首批 `2048` 帧预填就绪再启播并返回时钟锚点，彻底消除冷跳转时的指针回跳与旧帧串音；音量增益与四阶巴特沃斯（24 dB/oct）带通滤波均在实时回调线程无锁完成。

---

## 4. 内存与显存 LRU 管理

1. **Core 缓存**：
   - `AudioDecoder` 默认维护 `512 MB` PCM 分块 LRU；当多小时音频总 PCM 超过 `512 MB` 且请求短窗口（`<= 65536` 样本）时直接走持久化 Seek 窗口直读，避免为取一帧硬解 10 秒块或冲垮 LRU；
   - `Engine` 维护 **`1 GB`（`1024 MB`）** 瓦片 LRU，Key 为 **`(doc_id, config_hash, lod, tile_x)`**（改回历史配置可直接命中旧瓦片）；色板、Floor/Ceiling/Gamma、Mel/Lin/Log 切换均不触发后端重算。
2. **WebGL2 GPU 显存池（上限 `1 GB` / `1024 MB`）**：
   - `TileManager` 维护纹理 LRU，**严格保护 `lod === 0` 概览瓦片、播放头预取 `playheadKeys` 与当前在屏 `visibleKeys` 不被驱逐**，并限制并发请求上限（`MAX_CONCURRENT_FETCHES = 6`）与淘汰时显式调用 `gl.deleteTexture`；
   - 每张瓦片保留轻量 CPU 视图（`Uint16Array` / `Uint8Array`），用于 0 延迟十字准星 `dBFS` / 声像读数与 2D 断面跨瓦片插值采样。

---

## 5. 统一版本控制与打包分发

### 5.1 单一版本源（`VERSION` + `TONEMAP_VERSION`）
- 仓库根目录 [`VERSION`](../VERSION) 保存基准 SemVer（当前 `1.1.0`），构建时可通过环境变量 `TONEMAP_VERSION` 覆盖（自动剥离可选前导 `v`）。
- **C++ 侧**（`CMakeLists.txt` → `TONEMAP_VERSION_STRING` + `host/resources/tonemap.rc.in`）：同时注入 `tonemap version` 与 Windows `tonemap-gui.exe` `VS_VERSION_INFO`。
- **Node / Vite 侧**（`web/vite.config.ts` → `__APP_VERSION__`）：自动注入前端 `AboutDialog.svelte`。
- **打包脚本与 CI**（`scripts/package-windows.ps1`、`scripts/install-dev-msix.ps1`、`cmake/ci-triplets/`、`test.yml` & `release.yml`）：测试（三平台）与打包（Windows + Linux）拆分且共享 vcpkg Release-only 二进制缓存，全平台统一 `1` 天 Artifact 保留；发布 GitHub Release 时自动提取 Tag SemVer 注入全链路，`release.yml` 在 Windows 上通过 `-SkipMsix` 产出便携双 EXE，并同步产出 Linux CLI 压缩包自动挂载至 Release；微软商店 `.msix` 仅在本地通过 `scripts/package-windows.ps1`（自动读取 git 忽略的 `packaging/msix/msstore.local.json`）打包；外部 Agent 可通过 `tonemap skill` 或 [`skills/tonemap/SKILL.md`](../skills/tonemap/SKILL.md) 获取官方 Skill。

### 5.2 目标平台与产物

| 平台 | 当前实现状态 | 产物形态 |
| :--- | :--- | :--- |
| Windows 10/11 (x64) | 完整桌面端 + CLI（WebView2 + Vulkan Compute 自动探测 + 静态 `/MT` + 内嵌前端） | `Tonemap-<ver>-win64-portable.exe`（单文件 ~23 MB）、`tonemap-<ver>-win64-cli.exe`（~23 MB）、`Tonemap-<ver>-win64.msix`（含 GUI + CLI，~20 MB） |
| macOS (arm64) | Core + CLI + Catch2 单元测试（保留于 `test.yml`；未签名二进制暂不随 Release 预编译分发） | 源码自行构建 |
| Ubuntu / Linux (x64) | Core + CLI + Catch2 单元测试（WebKitGTK 桌面壳待补齐） | `Tonemap-<ver>-linux-x64.tar.gz` |
