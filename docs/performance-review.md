# 本地性能检查与 v1.1.0 – v1.2.3 优化记录

## 范围

本文档汇总 Tonemap 在 v1.1.0 – v1.2.3 周期内完成的核心性能优化、本地微基准实测结果及当前验证基线，涵盖 Vulkan 计算管线与显存常驻 PCM、自研 AVX2+FMA FFT/SIMD 内核、多核选区与体检加速、FFmpeg 解码、切曲资源回收、前后端帧去重、Canvas2D 合批/离屏缓存、零布局抖动事件管线与空闲休眠。所有优化均保持既有计量公式、采样精度与 CPU/GPU 数值一致性不变。

实测数据采样于 Windows（本机 i9-12950HX、Release 静态构建），用于定位与验证具体热点开销，不直接等同于所有低配机型的整机帧率。

---

## 1. v1.1.0 已交付优化项总览

| 领域 | 原瓶颈 / 风险 | v1.1.0 已落地实现 | 状态 |
| :--- | :--- | :--- | :--- |
| **Vulkan 冷启动延迟** | 首次开曲时同步探测驱动、编译 8 个 GLSL 着色器并初始化缓冲导致首屏卡顿 | `Engine::prewarm_compute_backend()` 经 `std::call_once` 派生后台线程异步执行 `dsp::vk::prewarm()`，启动即在后台完成设备选择、SPIR-V 编译与常用缓冲区预热 | 已完成 |
| **粗概览瓦片（LOD 0/1）计算** | Wavelet 模式下计算整曲概览瓦片需跑完 10 级 FIR 倍频程降采样金字塔，跨度大时耗时数百 ms 且尾块触发冷计划编译 | `core/src/vulkan/vulkan_wavelet.cpp` 新增 **GPU Direct-FFT 稀疏粗 LOD 快路径**：跨度 `> 4M` 样本时跳过 FIR 金字塔直接以居中 Tukey FFT 求值（单块 `~10–25 ms`），固定复用单批次 `VkFFT` 计划（`256/128/64`）与缓存 `dir_kern` 权重 | 已完成 |
| **冷加载二次解码** | 首开曲目时后台体检线程与首屏瓦片线程各自独立解码全曲，造成双倍 FFmpeg 解码与磁盘 I/O | `AudioDecoder::get_or_decode_chunk()` 对适配 `512 MB` PCM LRU 的常规曲目共享单趟顺序解码通道；超长多小时文件（`exceeds_pcm_cache()`）自动通过 `try_lock` 无阻塞分流至持久化随机 Seek 解码器 | 已完成 |
| **切曲与关闭阻塞** | 切曲时同步等待旧文档销毁或残留旧曲带通/循环/缓存状态 | 前端异步非阻塞发起 `document.close` 并立即调用 `frameCache.clear()`；后端 `PlaybackEngine::stop_if_document` 与 `doc_changed` 即时隔离重置带通、A-B 选区、循环与播放头状态 | 已完成 |
| **同帧重复 IPC（RTA / 电平表 / 示波器）** | `LevelMeter`、`SlicePane` 与 `Vectorscope` 在同一播放帧各自拉取 `TMR1`/`TMS1` 造成重复 IPC 与 FFT 计算 | 新增 `SharedFrameCache`（`web/src/bridge/frame_cache.ts`），在 `14 ms` 窗口内按 `(docId, round(timeSec * 1000))` 合并在途 Promise，且支持 `meterOnly` 复用同帧全谱结果 | 已完成 |
| **2D 重分配页错误风暴** | 缩放高频切瓦片时每块瓦片反复申请/释放 30–67 MB 临时缓冲触发内核缺页抖动 | `core/src/dsp/dsp_internal.hpp` 引入 `thread_local ThreadReassignScratch` 每工作线程复用缓存 | 已完成 |
| **示波器与 RTA 阻塞 UI 线程** | Windows 界面线程同步读 PCM 时若遇缓存缺失会阻塞窗口消息 | 改用 `SerialWorker` 独立常驻工作线程配合 WebView2 Deferral 异步完成 `scope` / `rta` 读取与计算 | 已完成 |
| **全曲导览与示波器重绘** | 播放期间每帧重画波形/LUFS/削波标记及示波器刻度网格 | 导览轨与示波器刻度均缓存至离屏背景层，播放帧仅绘制动态播放头、悬停线与实时轨迹 | 已完成 |
| **隐藏断面与过期瓦片竞争** | 隐藏的 2D 断面持续预取最精细瓦片；晚到的已取消瓦片覆盖新请求 | 按可视尺寸自动暂停隐藏断面绘制与精细预取；通过 `tile.setViewport` 单向通知实时中止过期在途瓦片，前端校验请求实例防止迟到响应污染新表项 | 已完成 |
| **编译增量与工程模块化** | 巨型单文件导致单点改动触发全量重编与职责耦合 | 将 C++ 拆分为 `dsp/`、`vulkan/`、`cli/` 独立编译单元，前端拆分为 `ui/{chrome,cards,menus}/`、`slice_overlays.ts` 与 `frame_cache.ts` | 已完成 |
| **静止空闲 GPU/rAF 功耗（v1.1.1）** | 静止无交互时 `requestAnimationFrame` 持续空转占用合成资源 | `SpectrogramRenderer` 在非播放且静止状态下自动停止 `rAF` 循环（`0%` 空闲渲染），任何输入/缩放/瓦片到达瞬间经 `ensureLoopRunning()` 零延迟唤醒 | 已完成 |
| **Vulkan 持久命令缓冲（v1.1.1）** | 每次 GPU 提交都申请/释放命令缓冲 | `VulkanContext` 复用单一持久 `VkCommandBuffer` + 3 秒有限围栏超时（5000 次提交仅 1 句柄、内存增量 `< 0.2 MB`） | 已完成 |
| **全量音频体检耗时（v1.1.2）** | 4 分钟 96 kHz 母带单线程体检耗时 `3.51 s`（4 路独立 FFT + 24 抽头逐样扫描 + 亿次标量 `log10f`） | `core/src/metrics/`（原 `audio_metrics.cpp`）实施立体声 4→2 FFT 频域线性复用、`TruePeakDetector` $O(1)$ 热区倒计时剪枝 + 双倍镜像连续 FIR 缓冲、24-bit 全精度无分支 `fast_power_to_db`，实测降至 **`2.09 s`（提速 1.68×，读数逐位一致）** | 已完成 |
| **Vulkan 512 MB 显存 PCM LRU + 着色器原地混音（v1.2.0）** | 切换声道（`W/A/S/D/X/V`）与重刷时重复通过 PCIe 上传 PCM 并出现切图黑屏 | 整曲立体声交错 PCM 常驻显存 LRU（`min(512 MB, 25% VRAM)`），由 `stft_window_pad` / `morlet_window` / `pcm_mix_slice` 原地混音（切声道 0 字节 PCIe 上传），配合磁盘持久化 `VkPipelineCache`、全栈预热与双代际零黑屏瓦片接管 | 已完成 |
| **自研 C++20 AVX2+FMA FFT & SIMD 向量化（v1.2.0）** | GPL `FFTW3` 许可受限且标量 `sqrtf/log10f` 构成频谱/体检热点 | 移除 `FFTW3`，自研 64B 对齐 AVX2+FMA R2C FFT（`N ≤ 4096` Stockham、`N ≥ 8192` Bailey 4-Step，全阶段仅加载 `W1`）及 8-wide `fft_complex_to_db` / `true_peak_eval_7x24_avx2` / `accumulate_stereo_env_avx2`；`512..65536` FFT 比 PFFFT 快 **1.42×–1.94×**，`fft_complex_to_db`（4097 bins）快 **12.14×** | 已完成 |
| **全曲体检 & 长选区多核并行与全频段缓存（v1.2.0）** | 192 kHz / 233 s Hi-Res 母带全曲体检 `4.79–5.25 s`，长选区及 `Alt+Drag` 扫频耗费数秒 | 全曲体检引入 AVX2 7 相 TruePeak / 立体声包络融合 / `memcpy` 块喂入 / 1/16 `countr_zero` 位深探针（CLI `analyze` `4.79 s → 2.10 s`，纯体检 `1.45 s` 冷 / `1.18 s` 温）；选区分析合为单遍并按 `100 ms` 边界 `2..6` 核并行 + 单文档 `SelectionFullBandCache`（192 kHz 233 s 全曲选区 **`453 ms`**、30 s 选区 **`36 ms`**） | 已完成 |
| **播放态 2D 断面与电平表共享单次 IPC（v1.2.0）** | 播放期 2D 断面与底部 `LevelMeter` 各自触发 `TMR1` 请求 | `SpectrogramRenderer.onPlaybackRtaFrame` 直接向 `LevelMeter` 推帧（`externalRtaDriven`），消除同帧重复 `TMR1` IPC | 已完成 |
| **全组件静止零功耗休眠与 GPU 感知缓存瘦身（v1.2.2）** | 240 Hz 下电平表每帧重建渐变与文本测量；独显机双端冗余缓存 1.5 GB 瓦片 | `LevelMeter` 离屏静态缓存 + 衰减归零休眠、`Vectorscope` 静止休眠、独显动态收紧瓦片 LRU（`256 MB / 256 MB`），192 kHz 母带峰值内存直降逾 1 GB | 已完成 |
| **节能笔记本 2D 断面合批、零回流鼠标管线与导览动态视口框（v1.2.3）** | 节能本开极光拖尾仅 `15–20 fps`（每帧 240 次径向渐变 + 480 次逐段 stroke + 500 次相位条 `fillRect`）；1000 Hz 鼠标移动引发同步布局抖动跌至 `1–5 fps`；跟随/缩放每帧重建导览背景；历史 `prefetchPlayheadTile` 冗余拉取 `LOD_max` | 相位条 `1×rows` `ImageData` 单次贴图、极光 32 档 Sprite Atlas + 32 桶星尘 + 缓存渐变 6 档丝带 + 视口 `Y→Hz` LUT；`pointermove` 改用 `offsetX/Y` 与 30 Hz 状态栏节流（0 同步回流）；导览视口框拆入动态层、拔除原生 `rtaLod` 预取、`TileLruCache` 缓存预序列化线缆字节，实测节能本平均帧由 **`20 fps → 120 fps`** | 已完成 |

---

## 2. 关键子系统本地实测

### 2.1 PCM 读取与示波器采样

使用 `materials/Studio_Master_96kHz.flac`，新建 `Engine` 并关闭后台全曲体检，首次请求 180 秒位置后连续测量 600 次缓存内请求：

| 项目 | 耗时 |
| :--- | :--- |
| 首次 PCM 缓存缺失（触发冷解码） | 150.25 ms |
| 缓存内请求平均值 | 0.0190 ms |
| 缓存内请求 P95 | 0.0195 ms |

诊断程序按需构建，不进入普通构建或 CTest：

```powershell
cmake --build --preset release --target tonemap_scope_benchmark
./build/release/core/tests/tonemap_scope_benchmark.exe ./materials/Studio_Master_96kHz.flac
```

### 2.2 全曲导览图层离屏缓存

使用真实 Canvas2D 的无头 Chrome 对照优化前后实现（画布 `1602 × 72` 物理像素，预热后交替 6 轮各 120 帧并含读回同步，取中位数）：

| 合成场景 | 优化前 | 离屏缓存后 |
| :--- | :--- | :--- |
| 5 分钟音频、无削波标记 | 1.03 ms/帧 | 0.030 ms/帧 |
| 1 小时音频、256 个削波标记 | 3.47 ms/帧 | 0.027 ms/帧 |

四种模式与缩放状态逐像素对照最大单通道差值为 `1/255`（首次绘制、缩放与尺寸变化时重建背景）。

### 2.3 高刷屏请求节流（240 Hz 模拟 1 秒）

- 示波器播放态采样上限提升至 `120 Hz`（`8 ms`），默认与 `SharedFrameCache` `14 ms` 窗口协同节流；
- 鼠标固定悬停在同一采样位置时仅发起首次请求；
- 组件不可见时不发起请求，恢复可见后即时刷新。

### 2.4 v1.2.0 自研 AVX2+FMA FFT 与 192 kHz Hi-Res 体检/选区实测

使用 `tonemap_core_tests "[bench][fft]"` 与 `materials/Innocence.flac`（192 kHz / 24-bit / 立体声 / 233 s / 4,474 万帧 / 152 MB）：

| 测试项 | 基线 | v1.2.0 优化后 | 提速 |
| :--- | ---: | ---: | ---: |
| R2C FFT `N = 512..65536`（vs PFFFT SSE） | `0.36..82.6 us` | **`0.20..53.67 us`** | **1.42×–1.94×** |
| `fft_complex_to_db`（4097 bins vs 标量） | `17.15 us` | **`1.41 us`** | **12.14×** |
| CLI `analyze Innocence.flac --json` | `4.79 s`（早期 `5.25 s`） | **`2.10 s`** | **2.28×** |
| `compute_audio_metrics`（冷解码 / 温 RAM） | ~`4.7 s` | **`1.45 s` / `1.18 s`** | **3.2×–4.0×** |
| 全曲选区 `compute_selection_metrics`（233 s） | 数秒 | **`453.4 ms`** | 多核并行 |
| 全曲选区 `Alt+Drag` 带通扫频（命中全频段缓存） | 数秒 | **`645.9 ms`** | 缓存 + 多核带通 |
| 30 s 选区（192 kHz = 576 万帧） | — | **`36.4 ms`** | 48 kHz 下约 `9 ms` |

---

## 3. 当前验证基线与观测边界

- **C++ Catch2 单元测试**：`ctest --test-dir build/release --output-on-failure` 共 **36/36** 通过（`tonemap_core_tests` **34/34** + `host/tests` **2/2**，涵盖自研 AVX2+FMA FFT/SIMD、2D 重分配、VQT、稀疏长音频、多核选区一致性、`f32/f64` 硬化、确定性停机、Vulkan/CPU 一致性、EOF True Peak flush、RPC 异步分发与 `scope_worker`）。
- **Web 前端静态检查与测试**：`oxlint --deny-warnings`、`svelte-check`（TS 7.1.2）、`npm test`（**52/52** 项，含 2D 断面/极光批处理与渲染器辅助模块单测）与 `npm run build` 全部通过。
- **实验室声学与 GPU/CPU 一致性校准**：`python scripts/lab_calibration.py` 共 **71/71** 通过（含 Suite E `f32/f64` 浮点硬化、Vulkan GPU vs CPU AVX2+FMA 2D-VQT PNG 像素级 **`0.00` u8 MAE** 一致性及官方 EBU Tech 3341/3342 WAV 向量）。

**观测边界说明**：
- 自 v1.1.1 起空闲静止时 `requestAnimationFrame` 自动休眠（GPU 重绘 `0%`），活跃缩放/播放时状态栏帧率反映真实交互刷新率；
- 跨代低配核显长期压力曲线与多小时无损/压缩混排极限压力测试仍建议在后续 macOS / Linux 桌面宿主合入阶段补充跨平台对照数据。
