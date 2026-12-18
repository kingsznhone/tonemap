# Tonemap 系统架构设计

本文档记录 **Tonemap** 实际落地的三层跨平台架构、线程模型、资源 LRU 生命周期、统一版本控制与打包分发方案。

---

## 1. 设计原则

1. **双语言栈克制原则**：全项目仅使用 **C++20**（计算与宿主）和 **TypeScript / WebGL2 / Svelte 5**（渲染与界面），零 Electron 运行时体积包袱。
2. **数据面与控制面彻底分离**：DSP 引擎仅产出 16-bit 原始 dBFS（`TMT1`）或带声像分量的（`TMT2`）二进制瓦片，以及示波器采样包（`TMS1`）；色调映射、频率轴重采样、十字准星、泛音标尺、测量尺 HUD 全部在前端零 IPC 完成。
3. **地图式按需计算（Tile Pyramid LOD）**：时间轴按 2× 分级构建瓦片金字塔，并引入施密特触发迟滞（Hysteresis）彻底消除边界 LOD 抖动。
4. **Core 层零平台依赖**：`core/` 不含任何 OS 头文件，可独立编译为 `tonemap_core` 静态库、`tonemap-cli` 与 `tonemap_core_tests`（Windows / macOS / Linux 全平台通过）。

---

## 2. 三层架构与职责边界

```text
+-----------------------------------------------------------------------+
| Layer 3: web/ (TypeScript + WebGL2 + Svelte 5 + Tailwind CSS v4)      |
| - web/src/renderer/: 纯 TS 渲染内核（零框架依赖，rAF 零 GC 热路径）    |
|   WebGLLayer · TileManager · OverlayLayer · SliceLayer · OverviewStrip|
| - web/src/ui/: 响应式组件（Toolbar · Inspector · Vectorscope · About） |
| - web/src/i18n/: 8 语种模块化本地化（自动匹配系统语言，默认回退英语）   |
+-------------------------------^-----------------------+---------------+
  tonemap://tile/* & scope/*    | (TMT1/TMT2/TMS1)      | JSON-RPC
+-------------------------------+-----------------------v---------------+
| Layer 2: host/ (C++20 原生 WebView 薄壳 + 内嵌 web/dist 静态资源)      |
| - Win32 + Edge WebView2 (已实现): HiDPI 居中、深色标题栏、原生文件拖放 |
| - 拦截 tonemap://app|tile|scope/* 自定义协议与外部 https:// 浏览器跳转 |
| - macOS (WKWebView) / Linux (WebKitGTK) 宿主接口预留于 platform_host  |
+-------------------------------^-----------------------+---------------+
                                | C++ 进程内直接调用     |
+-------------------------------+-----------------------v---------------+
| Layer 1: core/ (纯标准 C++20 静态库 `tonemap_core`)                    |
| - AudioDecoder: FFmpeg 解码、音轨元数据、快速 Seek 与分段 PCM 缓存     |
| - DSP / TileEngine: FFTW3 四引擎瓦片金字塔（SSWT/Wavelet/Multi/STFT）  |
| - AudioMetrics: 单趟计算 LUFS/TP/DR/波形/短期LUFS/Side频谱/削波/无损鉴定|
| - PlaybackEngine: miniaudio 低延迟播放、A-B 循环、双二阶带通独听       |
+-----------------------------------------------------------------------+
```

---

## 3. 并发与线程模型

- **Host / UI 主线程**：仅处理 Win32 消息循环、WebView2 回调与异步结果派发，不执行重计算。
- **Core 工作线程池**：并发计算当前视口可见瓦片，每个瓦片任务绑定 `generation_id` 与原子取消标记；低优先级后台线程执行单趟全曲体检（`AudioMetrics`）。
- **Audio 实时回调线程（`miniaudio`）**：通过无锁环形缓冲区读取解码线程预喂入的 PCM，并在实时音频线程中完成音量增益与双二阶带通滤波（严禁锁、堆分配或 I/O）。

---

## 4. 内存与显存 LRU 管理

1. **Core 瓦片缓存**：Key 包含 `(doc_id, generation_id, lod, tile_x)`；色板、Floor/Ceiling/Gamma、Mel/Lin/Log 切换均不触发后端重算。
2. **WebGL2 GPU 显存池（上限 `256 MB`）**：
   - `TileManager` 维护纹理 LRU，**严格保护当前在屏 `visibleKeys` 不被驱逐**，淘汰旧瓦片时显式调用 `gl.deleteTexture`；
   - 每张瓦片保留轻量 CPU 视图（`Uint16Array` / `Uint8Array`），用于 0 延迟十字准星 `dBFS` / 声像读数与 2D 断面采样。

---

## 5. 统一版本控制与打包分发

### 5.1 单一版本源（`VERSION` + `TONEMAP_VERSION`）
- 仓库根目录 [`VERSION`](../VERSION) 保存基准 SemVer（如 `0.1.0`），构建时可通过环境变量 `TONEMAP_VERSION` 覆盖（自动剥离可选前导 `v`）。
- **C++ 侧**（`CMakeLists.txt` → `TONEMAP_VERSION_STRING` + `host/resources/tonemap.rc.in`）：同时注入 `tonemap-cli --version` 与 Windows `.exe` `VS_VERSION_INFO`。
- **Node / Vite 侧**（`web/vite.config.ts` → `__APP_VERSION__`）：自动注入前端 `AboutDialog.svelte`。
- **打包脚本与 CI**（`scripts/package-windows.ps1`、`test.yml` & `release.yml`）：测试与多平台打包解耦；发布 GitHub Release 时自动提取 Tag SemVer 注入全链路，自动挂载免费便携版/压缩包，并通过可选 `MSIX_*` Secrets 产出 1 天有效期的微软商店 `.msix` Artifact。

### 5.2 目标平台与产物

| 平台 | 当前实现状态 | 产物形态 |
| :--- | :--- | :--- |
| Windows 10/11 (x64) | 完整桌面端（WebView2 + 静态链接 `/MT` + 内嵌前端） | `Tonemap-<ver>-win64-portable.exe`（单文件 ~20 MB）、`Tonemap-<ver>-win64.msix`（~9 MB）、`tonemap-cli.exe` |
| macOS (arm64) | Core + CLI + Catch2 单元测试（WKWebView 桌面壳待补齐） | `Tonemap-<ver>-macos-arm64.tar.gz` |
| Ubuntu / Linux (x64) | Core + CLI + Catch2 单元测试（WebKitGTK 桌面壳待补齐） | `Tonemap-<ver>-linux-x64.tar.gz` |
