# 工程编码规范与版本路线图

本文档约定 Tonemap 的代码风格、模块化内聚准则、跨平台红线、静态分析与测试基线，以及版本演进路线图。

---

## 1. C++20 编码规范（`core/` 与 `host/`）

- **标准与警告**：严格 C++20，MSVC `/W4`、GCC/Clang `-Wall -Wextra -Wpedantic` 保持零警告。
- **命名约定**：命名空间全小写（`tonemap`、`tonemap::dsp`、`tonemap::dsp::vk`、`tonemap::host`）；类型 `PascalCase`；函数与局部变量 `snake_case`；私有成员 `snake_case_`；常量 `kPascalCase`。
- **RAII 与实时音频线程**：所有 FFmpeg 对象必须用自定义删除器 `std::unique_ptr` 管理；`miniaudio` 实时回调严禁锁、动态内存分配与 I/O。
- **跨平台红线**：`core/` 严禁引入平台特定业务依赖；跨语言二进制协议（`TMT1` / `TMT2` / `TMS1` / `TMR1`）一律固定宽度小端序逐字段序列化；源码统一 UTF-8（无 BOM）+ LF。
- **CPU / Vulkan 零回归数值一致性**：所有新增或调整的时频变换（STFT / Multi-Res / VQT Wavelet / 2D 重分配 / 稀疏粗 LOD）必须在 `core/src/dsp/` 与 `core/src/vulkan/` 共享统一公式（如 `dsp_internal.hpp` 中的 `compute_vqt_fwhm_hz`），并通过 Catch2 与 `scripts/lab_calibration.py` 数值一致性验收（像素 MAE `0.00` u8）。

---

## 2. TypeScript / WebGL2 / Svelte 5 规范（`web/`）

- **静态分析与格式化红线**：
  - **`oxlint --deny-warnings src tests`**（`web/.oxlintrc.json` 启用 `typescript` / `unicorn` / `oxc` 插件，`correctness` 报错、`suspicious` 与 `perf` 零警告）；
  - **`svelte-check --tsconfig ./tsconfig.json`**（基于 TypeScript 7.1.2 + `@sveltejs/ts-content-mapper`，严格模式 `"strict": true` 与 `"noUncheckedIndexedAccess": true`）；
  - **`prettier --check`**（`web/.prettierrc.json` + `prettier-plugin-svelte`，`printWidth: 110`、双引号、尾逗号）；
  - **Tailwind CSS v4 规范类**：统一使用 Tailwind v4 标准语法与规范工具类，不手写冗余重复内联样式。
- **8 语种字典类型安全**：所有语言文件以 `web/src/i18n/locales/en.ts` 为 `TranslationKey` 唯一事实源，编译期强制校验零缺键、零多余键。
- **渲染循环隔离**：`web/src/renderer/` 为纯 TypeScript 模块，严禁依赖 Svelte 组件；`requestAnimationFrame` 与 `pointermove` 热路径保持零短命对象分配（Zero-GC）。
- **WebGL2 兼容**：着色器声明 `#version 300 es` 与 `precision highp float;`，核心路径不依赖非标准浮点纹理扩展。

---

## 3. 模块化与职责内聚准则

为避免巨型单文件导致编译耗时膨胀与回归风险，提交代码需遵循以下分层约束：
- **薄入口协调器**：`web/src/App.svelte`、`web/src/ui/Inspector.svelte`、`core/src/vulkan/vulkan_compute.cpp` 与 `core/src/cli/cli_main.cpp` 仅负责状态编排、子组件组合或命令路由，不堆积重逻辑；
- **前端按领域分层**：界面壳层放 `web/src/ui/chrome/`、检查器卡片放 `web/src/ui/cards/`、浮层与弹窗放 `web/src/ui/menus/`、2D 断面覆盖层数学与绘制独立于 `web/src/renderer/slice_overlays.ts`、帧级去重缓存封装于 `web/src/bridge/frame_cache.ts`；
- **C++ 按算法与管线拆 TU**：CPU DSP 拆分为 `dsp.cpp` / `dsp_stft.cpp` / `dsp_multires.cpp` / `dsp_wavelet.cpp`；Vulkan 拆分为上下文管理 `vulkan_context.cpp`、STFT/MultiRes `vulkan_stft.cpp` 与 Wavelet `vulkan_wavelet.cpp`；CLI 拆分为 `cli_common` / `cli_cmd_analyze` / `cli_cmd_render` / `cli_png_render`。

---

## 4. 测试与验收基线

- **C++ Catch2 单元测试（`ctest --test-dir build/release --output-on-failure`，共 19 项）**：
  1. `core_tests.cpp`（15 项）：16-bit dBFS 量化回环精度、`TMT1`/`TMT2` 序列化、STFT 窗函数与相干增益标定、28 级 LOD 金字塔（含 3 h / 24 h 超长音频与稀疏粗 LOD）、Engine 并发异步瓦片与取消、Multi-Res 交界平滑、采样率自适应窗长、全频段双边界 VQT（含 96 kHz 跨倍频程 `sr_oct` 单调性）、2D 重分配三引擎标定与跨瓦片无缝边界、Vulkan 硬件自动探测与 CPU/GPU 一致性；
  2. `stereo_scope_tests.cpp`（3 项）：`TMS1` 连续 PCM 采样与相关性/平衡计量、`TMR1` 56 字节 Header（含 `peakS`/`rmsS`）与 4 曲线标定；
  3. `host/tests/serial_worker_tests.cpp`（1 项）：Host 串行工作线程队列与生命周期校验。
- **前端验证（`cd web`）**：`npm run format:check`、`npm run lint`、`npm run check`、`npm test`（**29/29** Node 单元测试）与 `npm run build` 全部零警告、零错误通过。
- **实验室声学校准套件（`python scripts/lab_calibration.py`）**：覆盖 ITU-R BS.1770-4 / EBU R128、Tech 3342 LRA、4× True Peak ISP、粉红/布朗谱斜率、Vulkan vs CPU 渲染像素一致性（`0.00` u8 MAE）、Hi-Res/伪无损鉴定及官方 EBU Tech 3341/3342 WAV 测试向量，完整 **55/55** 通过。

---

## 5. 版本路线图（Roadmap）

### Phase 1 — v1.0.0（已完成）
- [x] `core`: FFmpeg 解码、FFTW3 四引擎瓦片金字塔（SSWT / Morlet Wavelet / Multi-Res / STFT）、`tonemap` CLI（`libpng` 无头 PNG 渲染 + JSON 体检）与 Catch2 单元测试
- [x] `core`: `miniaudio` 低延迟播放、A-B 循环、巴特沃斯带通独听与音量控制
- [x] `core`: 单趟全曲体检（LUFS / Short-Term LUFS / True Peak / TT-DR / 波形 / Side 频谱 / 削波定位 / Hi-Res 无损鉴定）
- [x] `host`: Windows 原生 WebView2 宿主（`tonemap-gui`）、内嵌前端资源、自定义协议、原生拖放与外部浏览器链接处理
- [x] `web`: Svelte 5 + Tailwind v4 + WebGL2 渲染器（6 套色板、Mel/线性/对数刻度、立体声声像着色、实时相位示波器、2D 断面 Tilt+冻结、48 px 合一导览轨、谐波游标、框选测量尺 HUD、sRGB 所见即所得 PNG 导出）
- [x] 8 语种国际化与「关于 Tonemap」弹窗、统一版本控制（`VERSION` + `TONEMAP_VERSION`）、静态单 EXE / MSIX 打包与 Agent Skill

### Phase 2 — v1.1.0 – v1.1.4（已完成，当前基准 `VERSION = 1.1.4`）
- [x] **Vulkan Compute 硬件计算核心与异步预热**：`volk` 动态探测（独显 → 核显 → CPU FFTW3 兜底，拒绝软渲染与 Dozen）、`VkFFT` + 8 个内嵌 GLSL 450 着色器全引擎加速、`Engine::prewarm_compute_backend()` 启动异步预热、以及 **GPU Direct-FFT 稀疏粗 LOD 0/1 快路径**（`~10–25 ms/tile`）
- [x] **全频段双边界 VQT 与 2D 时频重分配默认开启**：4 档单调 VQT（`0/6/12/20 Hz` + `sr_oct` 跨倍频程连续包络）、`48/72/96 BPO`（默认 `72`）、$Q \in \{12, 24, 36, 48\}$，完整覆盖 Wavelet / STFT / Multi-Res 2D 重分配与 Per-LOD 自适应窗长
- [x] **广播级计量合规（55/55 实验室校准通过）**：ITU-R BS.1770-4 Stage 2 精确 `(1, -2, 1)` 分子、5.0/5.1 环绕加权、EBU Tech 3342 LRA、8× 24 抽头 Kaiser 多相 True Peak（含精确 Hölder L1 剪枝）、逐声道指标与削波声道掩码
- [x] **立体声监听、实时表头与 2D 断面增强**：无锁声道监听路由与 `12/24/48 dB/oct` 多阶带通、`TMR1` 56 字节协议（含 Side 峰值/RMS）、`SharedFrameCache` 14 ms 帧去重、2D 断面目标参考斜率 `±3 dB` 走廊 / 静态峰值徽标 / 悬停读数
- [x] **全面工程模块化与静态工具链升级**：C++ `dsp/`、`vulkan/`、`cli/` 编译单元拆分，前端 `ui/{chrome,cards,menus}/`、`slice_overlays.ts`、`frame_cache.ts` 分层，以及 `oxlint` v1.99 + `svelte-check` v4.8 (TS 7.1.2) + Prettier 严格流水线
- [x] **9 套科学/母带色板与 FFmpeg 全生态音频扩展（v1.1.3）**：新增 `Plasma`、`Turbo` 与 `Ice` 色板并同步至 CLI 渲染；扩展至 39 种录音室/发烧/影院音频扩展名与 11 种主流影音容器筛选，补齐 `wmalossless` / `als` / `dst` 无损识别，并移除未使用的 `mp3lame` 编码器依赖
- [x] **交互精修、零闪烁缩放与实时扫频听诊（v1.1.4）**：修复 AB 选区末尾 400ms 取消/循环切状态、STFT 粗 LOD 2D 重分配回退、异常流解码防护、Win32 Alt/标题栏焦点与浏览器快捷键隔离；新增 AB 选区四边四角缩放、拖拽实时扫频带通试听、半速/倍速双显 0.1 BPM 选区浮窗、缩放同帧重绘零闪烁、`740 px` 极窄适配与 `< 960 px` 自动收起右侧面板、`200% (+6 dB)` 分段音量滑块、点击自动播放开关、播放期锁定 2D 断面/ST 响度、2D 断面峰值标注开关与 `Ctrl+滚轮` 缩频、导览 `Ctrl+点击` 定位平移、双击坐标轴分轴重置，以及 `Ctrl+方向键` 二维平移 + 方向键音频快进/快退

### 后续候选方向（不承诺版本号）
潜在的演进方向与功能备忘（A/B 对比与盲听、5.1/7.1 多声道控制面、批量质检、实时回环监听、macOS / Linux 桌面宿主等，视后续需求按需推进）统一记录于 [**后续规划备忘录（roadmap.md）**](./roadmap.md)。
