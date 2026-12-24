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
- **前端按领域分层**：界面壳层放 `web/src/ui/chrome/`、检查器卡片放 `web/src/ui/cards/`、浮层与弹窗放 `web/src/ui/menus/`、2D 断面覆盖层与极光声场独立于 `web/src/renderer/slice_overlays.ts` 与 `slice_nebula.ts`、帧级去重缓存封装于 `web/src/bridge/frame_cache.ts`；
- **C++ 按算法与管线拆 TU**：CPU DSP 拆分为 `fft_backend.cpp` / `fft_avx2.cpp`（独立 `/arch:AVX2` 或 `-mavx2 -mfma` 编译单元）/ `dsp.cpp` / `dsp_stft.cpp` / `dsp_multires.cpp` / `dsp_wavelet.cpp`；Vulkan 拆分为上下文管理 `vulkan_context.cpp`、STFT/MultiRes `vulkan_stft.cpp` 与 Wavelet `vulkan_wavelet.cpp`；CLI 拆分为 `cli_common` / `cli_cmd_analyze` / `cli_cmd_render` / `cli_png_render`。

---

## 4. 测试与验收基线

- **C++ Catch2 单元测试（`ctest --test-dir build/release --output-on-failure`，共 38 项）**：
  1. `tonemap_core_tests`（36 项，按子系统拆分为 7 个测试单元 + `test_helpers.hpp`）：覆盖 `types_and_metrics_tests.cpp`（量化、协议、TruePeak 与 `f32/f64` 坏浮点插值/超 0 硬化）、`dsp_stft_tests.cpp`（STFT / Multi-Res / 28 级 LOD / 自适应窗口）、`dsp_wavelet_tests.cpp`（VQT / SSWT / 2D 重分配与跨 tile 无缝拼接）、`engine_playback_tests.cpp`（Engine 并发取消、多小时稀疏解码与 `PlaybackEngine`）、`vulkan_compute_tests.cpp`（Vulkan 硬件探测、奇数 batch 脏缓冲隔离与 GPU/CPU 全像素差分）、`stereo_scope_tests.cpp`（`TMS1` 连续采样、带通示波器、`TMR1` 56 字节 Header 与全频段相关性色带）以及 `fft_backend_tests.cpp`（`64..262144` 自研 AVX2+FMA FFT 精度、`fft_complex_to_db` / `fft_power_to_db_inplace`、`true_peak_eval_7x24`、`accumulate_stereo_env`、`SelectionFullBandCache` 与长选区多线程并行一致性）；
  2. `host/tests/`（2 项）：`RpcDispatcher` 异步路由与 `SerialWorker` 串行工作线程生命周期校验。
- **前端验证（`cd web`）**：`npm run format:check`、`npm run lint`、`npm run check`、`npm test`（**52/52** Node 单元测试）与 `npm run build` 全部零警告、零错误通过。
- **异常格式与极端信号回归套件（`python scripts/weird_samples_test.py`，CI 自动运行）**：基于仓库跟踪的 `tests/fixtures/weird_audio/`（12 份无版权合成样本，涵盖 VBR MP3 / AAC / Opus / Vorbis / 24-bit 96 kHz FLAC / 双音轨 MKV / `f32` 超 0 dBFS + NaN/Inf / `f64` / 5.1 六声道 / 8 kHz DC+冲激 / 50 ms 超短音频 / 57.6 s 奇数 batch LOD 1），零外部 Python 依赖，完整 **39/39** 通过（有硬件 GPU 时自动开启 GPU/CPU 逐像素 PNG 差分）。
- **实验室声学校准套件（`python scripts/lab_calibration.py`）**：覆盖 ITU-R BS.1770-4 / EBU R128、Tech 3342 LRA、8× 24 抽头 Kaiser True Peak ISP、粉红/布朗谱斜率、Vulkan vs CPU 渲染像素一致性（`0.00` u8 MAE）、`f32/f64` 浮点硬化（Suite E）、Hi-Res/伪无损鉴定及官方 EBU Tech 3341/3342 WAV 测试向量，完整 **71/71** 通过。

---

## 5. 变更记录与后续规划

- 已发布的各版本变更记录统一维护于根目录 [**CHANGELOG.md**](../CHANGELOG.md)。
- 后续候选演进方向与待办构想统一维护于 [**docs/roadmap.md**](./roadmap.md)（不承诺版本号或排期）。
