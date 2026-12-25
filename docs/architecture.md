# Tonemap 系统架构设计

本文档记录 **Tonemap**（v1.2.6 模块化架构）实际落地的三层跨平台架构、模块目录布局、线程模型、资源 LRU 生命周期、统一版本控制与打包分发方案。

---

## 1. 设计原则

1. **双语言栈克制原则**：全项目仅使用 **C++20**（计算与宿主）和 **TypeScript / WebGL2 / Svelte 5**（渲染与界面），零 Electron 运行时体积包袱。
2. **数据面与控制面彻底分离**：DSP 引擎产出 16-bit 原始 dBFS（`TMT1`）或带声像分量的（`TMT2`）二进制瓦片、相位示波器采样包（`TMS1`）、立体声 RTA / 电平表帧（`TMR1`）以及高精度时域波形包络 / 原始采样流（`TMW1`）；色调映射、频率轴重采样、波形三线性 Mipmap 插值、十字准星、泛音标尺、参考斜率走廊与测量尺 HUD 全部在前端零 IPC 完成。
3. **地图式按需计算（Tile Pyramid LOD）**：时间轴按 2× 分级构建最多 28 级瓦片金字塔，并引入施密特触发迟滞（Hysteresis）彻底消除边界 LOD 抖动。
4. **Core 层零平台依赖与高内聚拆分**：`core/` 不含任何 OS 头文件（仅 Windows 可选线程优先级调优宏），按 DSP / Vulkan / CLI / 播放 / 体检拆分为独立编译单元，可独立编译为 `tonemap_core` 静态库、`tonemap` CLI 与 `tonemap_core_tests`（Windows / macOS / Linux 全平台通过）。

---

## 2. 三层架构与模块化目录布局

```text
+-----------------------------------------------------------------------+
| Layer 3: web/ (TypeScript 7 + WebGL2 + Svelte 5 + Tailwind CSS v4)    |
| - web/src/bridge/:                                                    |
|   client.ts · protocol.ts · prefs.ts · frame_cache.ts (SharedFrameCache)
| - web/src/renderer/: 纯 TS 渲染内核（零框架依赖，rAF 零 GC 热路径）    |
|   spectrogram_renderer.ts · playback_clock.ts · rta_feed.ts ·         |
|   slice_interaction.ts · freq_scale.ts · webgl_layer.ts ·             |
|   webgl_waveform.ts · tile_manager.ts · overlay_layer.ts ·            |
|   slice_overlays.ts · slice_nebula.ts · waveform_strip.ts ·           |
|   waveform_view_layer.ts · waveform_buckets.ts · waveform_chrome.ts · |
|   axis_drawing.ts · input_controller.ts · viewport.ts ·               |
|   viewport_animator.ts · playhead_follow.ts ·                         |
|   StereoScopeRenderer.ts · ScopeSampling.ts · colormaps.ts ·          |
|   shaders.ts · png_export.ts · synthetic_demo.ts                      |
| - web/src/ui/: 薄协调器 + Svelte 5 领域模块 + 按职责分目录组件         |
|   Inspector.svelte · shortcuts.ts · prefs_store.svelte.ts ·           |
|   dialog_action.ts · export_actions.ts · formatters.ts                |
|   chrome/: Toolbar · OverviewDock · BottomDock · LevelMeter ·         |
|            SlicePane · StageOverlays · StatusBar                      |
|   cards/:  SectionHeader · AudioInfoCard · ChannelMonitorCard ·       |
|            Vectorscope · AudioHealthCard · PlaybackCard ·             |
|            ToneMappingCard · StftConfigCard                           |
|   menus/:  ContextMenu · SliceContextMenu · LanguageMenu ·              |
|            ShortcutsDialog · SettingsDialog · AboutDialog               |
| - web/src/i18n/: 8 语种模块化本地化（自动匹配系统语言，默认回退英语）   |
+-------------------------------^-----------------------+---------------+
  tonemap://app|tile|scope|rta|wave/*| (TMT1/2·TMS1·TMR1·TMW1) | JSON-RPC
+-------------------------------+-----------------------v---------------+
| Layer 2: host/ (C++20 桌面宿主 `tonemap-gui` + 内嵌 web/dist 资源)      |
| - host/src/: main.cpp · platform_host.hpp · rpc_dispatcher.hpp/.cpp · |
|              serial_worker.hpp · embedded_assets.hpp · win32_utf8.hpp |
|              win32_uri_router.hpp/.cpp · win32_dialogs.hpp/.cpp ·     |
|              win32_webview_host.cpp                                   |
| - Win32 + Edge WebView2: HiDPI 居中、深色标题栏、强制 sRGB、          |
|   UI 线程 req_id 表托管 STA COM deferral + 单次解析 RPC 路由、        |
|   常驻串行工作线程处理 scope/rta、原生拖放与外部链接跳转                |
| - macOS (WKWebView) / Linux (WebKitGTK) 宿主接口预留于 platform_host  |
+-------------------------------^-----------------------+---------------+
                                | C++ 进程内直接调用     |
+-------------------------------+-----------------------v---------------+
| Layer 1: core/ (`tonemap_core` 静态库 + `tonemap` CLI + `libpng`)     |
| - core/src/: engine.cpp · engine_realtime.cpp · engine_internal.hpp ·  |
|              audio_decoder.cpp · audio_decoder_seek.cpp ·              |
|              decoder_internal.hpp · playback_engine.cpp                |
| - core/src/metrics/: metrics_internal.hpp · audio_metrics_full.cpp ·  |
|                      audio_metrics_selection.cpp ·                    |
|                      audio_authenticity.cpp                           |
| - core/src/dsp/: fft_backend.hpp/.cpp · fft_avx2.cpp · dsp_internal.hpp|
|                  dsp.cpp · dsp_stft.cpp · dsp_multires.cpp ·           |
|                  dsp_wavelet.cpp                                       |
| - core/src/vulkan/: vulkan_compute.hpp/.cpp · vulkan_context.hpp/.cpp |
|                     vulkan_stft.cpp · vulkan_wavelet.cpp ·            |
|                     embedded_shaders.hpp · shaders/*.comp (9 GLSL 450)|
| - core/src/cli/: cli_main.cpp · cli_common.hpp/.cpp ·                 |
|                  cli_cmd_analyze.cpp · cli_cmd_render.cpp ·           |
|                  cli_png_render.hpp/.cpp · cli_embedded_skill.hpp     |
+-----------------------------------------------------------------------+
```

---

## 3. 核心数据流与线程模型

- **Host / UI 主线程**：仅处理 Win32 消息循环、WebView2 回调与异步结果派发，不执行重计算；`tonemap://scope/*` / `tonemap://rta/*` 经 `scope_worker`，`tonemap://wave/*` 经独立 `wave_worker`（互不阻塞），各自在常驻 `SerialWorker` 工作线程执行 PCM 读取与 FFT/电平/波形 Mipmap 计算，再通过 WebView2 Deferral 回到界面线程完成响应。
- **前端 `SharedFrameCache`（`web/src/bridge/frame_cache.ts`）与播放态单 IPC 复用**：以 `14 ms` 去重窗口（`DEFAULT_FRAME_DEDUP_MS = 14`）合并同一 `(docId, round(timeSec * 1000))` 帧的 `TMR1` 与 `TMS1` 请求并共享在途 Promise；播放期间开启 2D 断面时，`SpectrogramRenderer.onPlaybackRtaFrame` 直接把已取回的 `TMR1` 帧推送至 `LevelMeter`（`externalRtaDriven`），消除同帧重复 `TMR1` 拉取。
- **多核全曲体检流式流水线与 `SelectionFullBandCache`（`core/src/metrics/`）**：全曲体检（`audio_metrics_full.cpp`）与选区分析（`audio_metrics_selection.cpp`）共用 `metrics_internal.hpp` 的 BS.1770 / EBU LRA / TT-DR / 8× TruePeak 内核——全曲体检对 `≥ 6 s` 音轨采用「1 解码线程 + `2..6` 条 `BELOW_NORMAL` 工作线程」的有界 3 秒分片流式并行流水线（含 100 ms IIR/FIR/Hann 重叠预热与严格时序归约），选区分析对 `≥ 262,144` 帧且命中内存 PCM LRU 的长选区按精确 `100 ms` 边界并行切分，同时为每个文档维护 1 项按 `(stream_index, s0, s1)` 隔离的全频段选区缓存，使 `Alt+Drag` 频带扫频跳过全频段与 FFT 重算。
- **Core 工作线程池 + Vulkan Compute 自动探测与异步预热**：
  - 线程池大小钳位在 `[2, 6]`（半数逻辑核），采用 LIFO 调度优先响应最新在屏瓦片，并在 Windows 上设为 `THREAD_PRIORITY_BELOW_NORMAL` 防止重计算抢占 DWM / WebView2 合成；
  - 启动阶段由 `Engine::prewarm_compute_backend()` 通过 `std::call_once` 派生后台线程执行 `dsp::vk::prewarm()`，异步完成 `volk` 硬件探测（**原生独显 → 原生核显 → CPU AVX2+FMA / Apple vDSP / PFFFT 兜底**，严格过滤 `CPU`/`VIRTUAL_GPU` 及 Dozen/WARP/llvmpipe/SwiftShader 软渲染层）、磁盘持久化 `VkPipelineCache` 载入、9 个内嵌 GLSL 450 着色器 SPIR-V 编译、关键 VkFFT / CPU FFT 计划与持久化 Staging 缓冲预热，零阻塞首屏启动；
  - Vulkan 端内置 `min(512 MB, 25% VRAM)` 整曲 PCM 显存常驻 LRU 缓存，立体声整轨交错共享上传一次后由 `stft_window_pad` / `morlet_window` / `pcm_mix_slice` 原地混音 `L / R / Mid / Side`，`W/A/S/D/X/V` 切声道实现 0 字节 PCIe 上传；遇到 `VK_ERROR_DEVICE_LOST` 或显存异常时自动无缝回退至 CPU FFT；
  - `AudioDecoder` 对常规尺寸音频（≤ `512 MB` PCM）共享单趟顺序解码避免冷加载二次解码；对多小时超长音频（`> 512 MB`）通过独立持久化随机 Seek 上下文（`seek_mutex_`）直读，不与后台体检线程（`decode_mutex_`）互相阻塞。
- **Audio 实时回调线程（`miniaudio`）与切曲隔离**：
  - 通过带单调 `seek_epoch` 标记的无锁 SPSC 环形缓冲区（`32768` 帧）读取解码线程预填的 PCM；`play()` / `seek()` 先等待首批 `2048` 帧预填就绪再启播并返回时钟锚点，消除冷跳转回跳与旧帧串音；
  - 实时回调线程无锁完成声道监听路由（`MonoMix` / `StereoPan` 原样立体声、`Left`、`Right`、`Mid`、`Side`）、增益缩放，以及多级串联双二阶巴特沃斯带通滤波（支持 **`12 / 24 / 48 dB/oct`**，分别对应 1 / 2 / 4 级 HP + LP 级联）；
  - 切换或关闭文档时，前端异步触发 `document.close`（零阻塞主线程）并立即执行 `frameCache.clear()`，后端 `PlaybackEngine::stop_if_document` 与 `doc_changed` 自动重置带通开关、A-B 选区、循环区间、播放头位置与 EOF 标记，保证曲目间会话状态彻底隔离。

---

## 4. 内存与显存 LRU 管理

1. **Core 缓存**：
   - `AudioDecoder` 默认维护 `512 MB` PCM 分块 LRU；当多小时音频总 PCM 超过 `512 MB` 且请求短窗口（`<= 65536` 样本）时直接走持久化 Seek 窗口直读，避免为取一帧硬解 10 秒块或冲垮 LRU；
   - `Engine` 维护预序列化线缆字节瓦片 LRU（GPU 感知动态预算：独显 **`256 MB`**、核显 **`384 MB`**、纯 CPU **`1024 MB`**），Key 为 **`(doc_id, config_hash, lod, tile_x)`**（命中仅回填 4 字节 `generation_id`，改回历史配置直接复用）；色板、Floor/Ceiling/Gamma、Mel/Lin/Log 切换均不触发后端重算。
2. **WebGL2 前端瓦片池（GPU 感知联合显存 + CPU 账本上限：独显 `256 MB` / 核显 `320 MB` / CPU `512 MB`）**：
   - `TileManager` 维护纹理 LRU，**严格保护 `lod === 0` 概览瓦片、播放头预取 `playheadKeys` 与当前在屏 `visibleKeys` 不被驱逐**，并限制并发请求上限（`MAX_CONCURRENT_FETCHES = 6`）与淘汰时显式调用 `gl.deleteTexture`；
   - 每张瓦片保留轻量 CPU 视图（`Uint16Array` / `Uint8Array`），用于 0 延迟十字准星 `dBFS` / 声像读数与 2D 断面跨瓦片插值采样。

---

## 5. 统一版本控制与打包分发

### 5.1 单一版本源（`VERSION` + `TONEMAP_VERSION`）
- 仓库根目录 [`VERSION`](../VERSION) 保存基准 SemVer（当前 `1.2.6`），构建时可通过环境变量 `TONEMAP_VERSION` 覆盖（自动剥离可选前导 `v`）。
- **C++ 侧**（`CMakeLists.txt` → `TONEMAP_VERSION_STRING` + `host/resources/tonemap.rc.in`）：同时注入 `tonemap version` 与 Windows `tonemap-gui.exe` `VS_VERSION_INFO`。
- **Node / Vite 侧**（`web/vite.config.ts` → `__APP_VERSION__`）：自动注入前端 `AboutDialog.svelte`。
- **打包脚本与 CI**（`scripts/package-windows.ps1`、`scripts/install-dev-msix.ps1`、`cmake/ci-triplets/`、`test.yml` & `release.yml`）：测试（三平台）与打包（Windows + Linux）拆分且共享 vcpkg Release-only 二进制缓存，全平台统一 `1` 天 Artifact 保留；发布 GitHub Release 时自动提取 Tag SemVer 注入全链路，`release.yml` 在 Windows 上通过 `-SkipMsix` 产出便携双 EXE，并同步产出 Linux CLI 压缩包自动挂载至 Release；微软商店 `.msix` 仅在本地通过 `scripts/package-windows.ps1`（自动读取 git 忽略的 `packaging/msix/msstore.local.json`）打包；外部 Agent 可通过 `tonemap skill` 或 [`skills/tonemap/SKILL.md`](../skills/tonemap/SKILL.md) 获取官方 Skill。

### 5.2 目标平台与产物

| 平台 | 当前实现状态 | 产物形态 |
| :--- | :--- | :--- |
| Windows 10/11 (x64) | 完整桌面端 + CLI（WebView2 + Vulkan Compute 自动探测 + 静态 `/MT` + 内嵌前端） | `Tonemap-<ver>-win64-portable.exe`（单文件 ~23 MB）、`tonemap-<ver>-win64-cli.exe`（~23 MB）、`Tonemap-<ver>-win64.msix`（含 GUI + CLI，~20 MB） |
| macOS (arm64) | Core + CLI + Catch2 单元测试（动态链接 LGPL-2.1+ FFmpeg `.dylib` + 系统 `Accelerate/vDSP` + `@executable_path/../Frameworks` RPATH，保留于 `test.yml`；未签名二进制暂不随 Release 预编译分发） | 源码自行构建 |
| Ubuntu / Linux (x64) | Core + CLI + Catch2 单元测试（WebKitGTK 桌面壳待补齐） | `Tonemap-<ver>-linux-x64.tar.gz` |
