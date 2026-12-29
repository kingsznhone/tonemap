# Changelog

All notable changes to **Tonemap** are documented in this file.  
For candidate future ideas and unscheduled backlog items, see [docs/roadmap.md](./docs/roadmap.md).

---

## [1.3.1] - 2026-12-29

### Improved
- **Single-Pass 8× Horizontally Supersampled WebGL2 Waveform Renderer（单 Pass `RGBA32F` 1D 纹理 + 8× 水平超采样解析波形着色器）**：
  - 将 WebGL2 波形包络渲染进一步升级为**单次 4 顶点全屏 Quad 绘制**（同时合成 Peak 与 RMS，约 90% 像素提前早退），在每个物理像素列内执行 **8 路分层水平子像素采样 × 解析垂直像素盒积分**，彻底零 `dFdx/dFdy`；
  - 在彻底消除滚动齿尖闪烁（亚像素平移亮度波动 `< 0.01%`）的同时，完整恢复 **`minBucketPx = max(0.75 px, 0.5× dpr)`** 全分辨率细密桶宽，解决 v1.3.0 为防抖放宽桶宽导致部分缩放比例下波形偏粗的问题；
  - 将 `collectWorldBuckets` 三线性过渡带由 `[1.0×, 2.0×]` 收窄至 `[1.0×, 1.45×]`（`smoothstep` 曲线），保证 2× 缩放跨级严格 C0 连续无跳变，同时让每个缩放倍频程内 **55% 的区间保持 100% 未合并的锐利瞬态针尖**（前端单测增至 **66 / 66 通过**）。

---

## [1.3.0] - 2026-12-28

### Added
- **CLI Headless Precision Waveform PNG Renderer（`tonemap render --mode waveform` 无头高精度波形出图）**：
  - `tonemap render` 新增 `--mode waveform`（别名 `wave`），直接复用 C++ 核心 `sample_waveform_range`（`TMW1`）生成与 GUI 视觉对齐的高精度 RGB24 波形 PNG：
    - 宽跨度自动绘制 **Peak 外包络 + 自适应 RMS 核 + 抗锯齿轮廓线**，双声道自动呈青/粉双轨布局；
    - 深缩放切片（如削波点附近 `±5 ms`）自动切换至 **4× Lanczos-3 抗锯齿插值曲线 + 独立采样点圆点**，配合虚线 `±0 dBFS` 警戒线及可开关的平顶红/浮点橙削波高亮；
    - 新增 `--amp <val>`（纵轴线性振幅上限 `(0, 16]`，默认自动适配 `1.05` 或浮点超 0 dBFS 余量）与 `--no-clip-markers` 开关，并在 `--json` 回执中输出 `mode`、`waveMode`、`lanes`、`samplesOrCols`、`peakLinear`、`hasClip`、`ampMax`。
- **Full-Track, Selection & Bandpass Stereo Phase Correlation（全曲、选区与带通立体声相位相关度指标）**：
  - `AudioMetrics` 与 `SelectionMetrics` 新增 `phase_correlation`（全区间 `L·R / sqrt(ΣL²·ΣR²)`，范围 `[-1, +1]`）、`min_phase_correlation`（活跃 100 ms 窗口最差瞬时相位相关度，精准捕捉短暂反相）及 `band_phase_correlation`（带通频段内相位相关度）；
  - `tonemap analyze` 在 `stereo` JSON 中输出 `phaseCorrelation` / `minPhaseCorrelation`，在 `selection` JSON 中同步输出选区及带通相位相关度，并新增 Catch2 `[phase]` 单元测试覆盖同相/反相/双频段混相与瞬时反相跌落。
- **CLI Compute Backend Selector & STFT Window Function（CLI 计算后端指定与 5 种窗函数对齐 GUI）**：
  - `tonemap render` 新增 `--backend <auto|dgpu|igpu|cpu>`（保留 `--cpu` 为 `--backend cpu` 兼容别名）与 `--window-fn <hann|hamming|blackman_harris|kaiser|flattop>`，与 GUI 高级设置及 STFT 面板全面对齐；
  - `tonemap version --json` 新增 `availableBackends` 数组，列出本机探测到的全部硬件 Vulkan 独显/核显设备。
- **CLI Headless 2D Spectrum Slice PNG Renderer（`tonemap render --mode slice` 无头 2D 频谱断面出图）**：
  - `tonemap render` 新增 `--mode slice`（别名 `2d` / `rta`），直接复用核心 `sample_stereo_rta`（`TMR1`）与 `analyze_selection` 渲染高可读 2D 频谱断面 PNG：
    - 传入 `--time <sec>`（别名 `--at`）输出指定时刻瞬时 2D 断面（含 **Mid/Side** 或 `--channel stereo_pan` **L/R 双曲线**、底部 **全频段 `φ` 相位相关度色带**与 **Top 1–3 峰值金钉**），并在 `--json` 回执中同步输出该时刻瞬时 L/R/M/S 峰值与 RMS、相位相关性、声像平衡及 Top 1–5 精确 `(hz, db)` 峰值表；
    - 传入 `--start`/`--end`（不传 `--time`）输出 A-B 选区（或全曲）功率均值 2D 断面；
    - 新增 `--tilt <0..7.5>` 斜率补偿（以 `1 kHz` 为支点，自动叠画 `±3 dB` 母带目标走廊），默认 `log` 刻度（支持 `--scale log|mel|linear`）。
- **Multi-Stream Container Selection & Complete Analysis JSON（多音轨容器 `--stream <index>` 指定与完整体检 JSON 透出）**：
  - `tonemap analyze` 与 `tonemap render`（频谱 / 波形 / 2D 断面全模式）新增 `--stream <index>`，支持直接分析或渲染 MKV / MP4 等多音轨容器中的任意音轨；
  - `tonemap analyze` JSON 补齐透出全曲与选区的波峰因数 `crestDb`、选区 5 频段能量占比 `bandEnergyPct`（`sub_20_60` / `bass_60_250` / `mid_250_2k` / `high_2k_8k` / `air_8k_20k`）及带通能量占比 `bandEnergyPctBox`。
- **Embedded Agent Skill & CLI Docs Parity（内置 `tonemap skill` 与中英文 CLI 文档全面同步）**：
  - 同步更新随 `tonemap.exe` 内置编译的 `skills/tonemap/SKILL.md` 及 `docs/cli.md` / `docs/cli.zh-CN.md`，补齐 `--stream`、`--range`、`--bandpass`、`--mode waveform`、`--mode slice`、`--time`、`--tilt`、`--amp`、`--backend`、`--window-fn` 与完整 JSON Schema；`scripts/weird_samples_test.py` 扩充至 **47/47 项**端到端回归校验。

- **Waveform Y-Axis Scale Switch (`Linear` ⇄ `dBFS`) & Pixel-Density Adaptive Ticks（波形纵轴线性/分贝切换与像素密度自适应刻度）**：
  - 波形模式右键菜单新增「纵轴刻度：切换为 dBFS (`0dB / -6dB / -12dB / -∞`) ⇄ 线性 (`+1.00 / +0.50 / 0`)」一键切换（全 8 语种 + 本地持久化）；
  - 纵轴刻度步进改为根据轨道实际 CSS 像素高度与当前振幅缩放实时自适应：矮双轨紧凑收敛防重叠，大屏/单轨或纵轴放大后自动加密展示更细刻度。

### Fixed
- **Waveform Right-Click Readout Sampling & Copy Format（修复波形模式右键菜单复制读数串台频谱 dBFS 并出现 `| — |` 的问题）**：修正 `SpectrogramRenderer` 的 `onRightClick` 在波形模式下误采样后台隐藏频谱图 `tileManager.sampleDbAt()` 且遗漏 `waveAmp` 的缺陷，改为直接采样当前波形轨道真实振幅与真实 dBFS（如 `00:36.107 | L: +0.6240 | -4.1 dBFS`），同时兜底消除数据未就绪时的 `| — |` 空占位符。
- **Waveform Scroll Tooth Shimmering（消除波形中近景跟踪播放时的竖齿闪烁/抖动）**：将 WebGL2 波形丝带由 `TRIANGLE_STRIP + dFdx/dFdy` 升级为 **零 `dFdx` 解析实例化梯形着色器**（按单段精确解析斜率抗锯齿并严格钳位峰值顶底，彻底消除硬件 2×2 像素块差分在尖峰处奇偶像素翻跳导致的明暗频闪），并将最小桶宽下限由 `0.5× dpr` 提升至 `max(1.5 px, 1.0× dpr)` 根除亚像素空间混叠。

---

## [1.2.9] - 2026-12-28

### Added
- **Windows Precision Touchpad Native 4-Gesture Support（笔记本精密触控板原生四手势交互）**：
  - 新增 `wheel_gesture.ts`（`WheelGestureClassifier`），基于 100%–200% DPI 实机指纹精确区分物理鼠标滚轮（`±120` 硬件刻度且 `wheelDeltaY ≠ -deltaY`）与触控板双指手势（含 `180 ms` 手势会话滞回与实机回放回归单测，前端单测增至 **63/63 通过**）：
    - **双指横向 / 纵向 / 万向滑**：1:1 零滞后跟手平移时间轴与频率轴（波形模式仅水平平移时间轴；右侧 2D 断面支持双指纵滑平移频率轴）；
    - **双指捏合 / 张开**：120–240 Hz 连续指数缩放时间轴；结合 `window keydown/keyup` 物理 `Alt` 状态追踪绕开 Windows DirectManipulation 合成事件丢弃 `ev.altKey` 的限制，支持 **`Alt + 双指捏合`**（或在左侧纵轴上捏合）连续缩放频率轴与波形振幅；
    - **物理鼠标滚轮**保持原有阻尼缩放与 `Shift` / `Alt` 行为零变化。

### Fixed
- **Waveform Y-Axis Wheel Routing（修复波形模式纵坐标滚轮无法缩放波形反带动右侧 2D 断面）**：修正 `SpectrogramRenderer` 中主图 `InputController` 的 `onSmoothZoomFreq` 误传 `forceFreqAxis = true` 的问题，确保波形模式下左侧纵坐标滚轮、`Alt+滚轮`、`Alt+捏合` 与 `Alt+↑↓` 均正确缩放波形振幅，同时保持右侧 2D 断面滚轮/捏合独立缩放频率轴。
- **Non-Canvas Browser Pinch-Zoom & Swipe Navigation Guard（禁用非画布区浏览器级页面缩放与滑动导航）**：在 Win32 WebView2 宿主关闭 `ICoreWebView2Settings6::IsSwipeNavigationEnabled`，同时保留原生捏合事件送达画布，并配合前端全局 `window` `Ctrl+wheel` 拦截、`overscroll-behavior: none` 与 `touch-action: none`（侧边栏 `.scroller` 保留 `pan-y`），彻底杜绝在顶栏/侧边栏双指捏合导致整页放大拖动。

---

## [1.2.8] - 2026-12-27

### Added
- **Toolbar Spectrogram / Waveform Sliding Switch & Progressive Responsive Layout（顶栏双图标滑动视图开关与渐进响应式折叠）**：
  - 移除主图右上角「波形 返回频谱 (Tab)」悬浮遮挡条，在顶栏新增紧凑的四边对称锚定 `[ 频谱柱 | 对称波形 ]` 双图标滑动切换开关（与 `Tab` 双向同步，琥珀/青色平滑滑动，全 DPI 四向等距居中）；
  - 顶栏升级为渐进响应式图标化布局：`≥ 1280 px` 完整展示所有文字标签，`1024–1279 px` 自动将布局区（`导览 / 断面 / 面板`）与文件区收为图标并将频率轴切为下拉框，`< 1024 px` 窄屏/半屏进一步将 `声像 / 网格 / 泛音` 收为图标，缩至 ~730 px 亦不裁切任何按钮。

### Changed
- **Clip Marker Switch Unified with Waveform Flat-Top Highlights（削波标记开关联动波形平顶高亮并去除冗余顶针）**：
  - 移除波形图顶边与顶部导览条功能重复的 `2×5 px` 红色短竖针（GPU 波形模式每帧再省去一层 Canvas2D 叠加绘制）；
  - 将波形平顶红色/浮点橙色采样点及包络削波高亮条接入侧栏「削波标记」开关（水平 `±0 dB` 满幅参考虚线常驻），并同步精简全 8 语种文案与提示。
- **Zoom-Preserving Clip Jump Navigation（削波点前后跳转保持当前缩放倍率）**：`focusTimePoint` 仅在全曲全景状态下自动放大至 `0.90 s`；当用户已手动放大到任意倍率（如 `2 ms` 细看平顶削波）时，点击 `< / >` 跳转前后削波点严格维持当前缩放跨度并居中聚焦目标点。

### Fixed
- **Waveform Mode UX & Cross-Pane Polish（修复 Issue #6 报告的 5 项波形模式缺陷与交互遗漏）**：
  - **独立波形加载指示灯**：波形模式下顶部加载条改由波形自身在途状态 `waveInflight` 驱动，不再因频谱瓦片未加载完而持续闪烁；
  - **右侧 2D 断面滚轮与双击隔离**：修复波形模式下在右侧 2D 断面滚轮或双击错误缩放/复位左侧波形振幅的联动问题，现始终作用于 2D 断面频率轴；
  - **底部状态栏与右键菜单波形语义统一**：补齐全 8 语种波形悬停默认提示，彻底移除波形模式下状态栏边界态与右键「复制读数」残留的 `F:xxx` 频率/音高，右键导出与复制文本及默认后缀（`-waveform.png`）同步切换为波形语义；
  - **波形模式下屏蔽泛音钉住**：隐藏波形右键菜单中的「钉住/清除泛音」项并拦截波形下的 `Shift+单击` 钉住泛音；
  - **侧边栏「峰值与削波」标题防截断**：存在削波事件时将 `< / >` 削波跳转与时间戳拆入标题下方独立紧凑玫瑰红子行，彻底避免标题被挤断。

---

## [1.2.7] - 2026-12-26

### Added
- **Runtime Compute Backend Selector in Preferences（高级设置支持实时切换计算后端）**：在设置弹窗「计算后端」区域新增下拉选择框（支持全 8 语种与本地持久化），可在 **自动优先（独显 → 核显 → CPU） / Vulkan 独显 / Vulkan 核显 (UMA) / 纯 CPU 硬算（AVX2 / PFFFT）** 之间免重启热切换，切换时安全重建目标物理设备上下文、自适应调整瓦片缓存预算并立即重绘在屏频谱，方便双显卡笔记本对比独显、核显 UMA 与纯 CPU 性能表现。
- **CLI Selection & Bandpass Audit + Suite F Lab Calibration（`tonemap analyze` 新增 `--range` / `--bandpass` 与实验室校准 F 套件）**：
  - `tonemap analyze` 新增 `--range <start>:<end>` 与 `--bandpass <lo>:<hi>[:<slope>]` 选项（及 `loudness.rmsDbfs` / `selection` JSON 字段），支持命令行直接审计 A-B 选区与 12/24/48 dB/oct 级联 Butterworth 带通频段计量；
  - `scripts/lab_calibration.py` 扩充 **Suite F（20 项新增校验，全套增至 91/91 项零误差通过）**，覆盖 TT-DR (DR14) 跨采样率脉冲解析校准、20.16 kHz (`0.42 fs`) / 3.000 s 多核接缝 / EOF 尾段 True Peak ISP、BS.1770-4 5.1 LFE 剔除与环绕 `+1.49 dB` 加权、全曲多核 vs 选区并行一致性以及 12/24/48 dB/oct Butterworth 截止点与倍频程滚降精度。

### Changed
- **WebGL2 GPU-Accelerated Waveform Renderer（波形视图全面升级至 WebGL2 GPU 硬件渲染）**：
  - 新增 `webgl_waveform.ts`（复用 `WebGLLayer` 同一 WebGL2 上下文与 `glCanvas`，与频谱图保持对称的「GPU 数据面 + 透明 2D 叠加层」分层架构）：
    - **包络丝带渲染（`TRIANGLE_STRIP` + `dFdx/dFdy` 解析亚像素抗锯齿）**：直接将世界锁定三线性桶以 `O(N)` 三角带提交 GPU（单帧 `< 0.2 ms`），彻底绕开 Chromium Skia 对万级顶点凹多边形的 CPU 扫描线三角化（`GrTriangulator`）以及 50–200 MB 离屏 MSAA 画布周期性重烤卡顿；
    - **深缩放原始采样与 4× Lanczos 曲线（Instanced SDF Capsule）**：单次 `drawArraysInstanced` 绘制上万段带精确圆角衔接的原始采样折线、4× Lanczos-3 虚线曲线、采样点圆点与超 0 dBFS 削波条，彻底消除 4K 核显深缩放 `lineJoin="round"` 暴跌至 5 fps 的瓶颈；
  - `overlayCanvas`（`waveform_view_layer.ts`）将坐标轴、网格、±0 dBFS 警戒红线与 `L/R` 徽标一次性烘焙至透明 `staticBgCanvas`（滚动零重绘），同时保留 Canvas2D 双层缓存路径作为 WebGL 上下文丢失或无头单测兜底。
- **Multi-Core Full-Track Audio Metrics & Dedicated `wave_worker`（全曲体检多核并行流水线与波形独立工作线程）**：
  - 将全曲音频体检（`core/src/metrics/audio_metrics_full.cpp`）升级为 **「1 顺序解码生产者 + 2–6 `BELOW_NORMAL` 后台分析线程」有界流式并行流水线**：按精确 3 秒 `dr_block_len` 边界切片并携带 `max(100 ms K-weighting 预热, env_window, 24-tap TruePeak FIR)` 前置重叠窗，最后按严格时序归约；在不抢占前端合成且保持 `O(1)` 有界队列内存的前提下，显著加速 192 kHz / 384 kHz Hi-Res 与长音轨冷开体检，全套 **91/91 项实验室声学校准与 EBU Tech 3341/3342 零误差通过**；
  - 在 Windows 宿主（`host/src/win32_webview_host.cpp`）中为 `tonemap://wave/*` 拆出独立 `wave_worker`，避免首次切换波形视图构建 24 MB Mipmap 金字塔时阻塞同帧 `tonemap://rta/*` 与 `tonemap://scope/*` 实时电平/示波器流。
- **C++ Core Modularization（C++ 核心引擎与解码器模块化拆分）**：将单体 `engine.cpp` 拆分为 `engine_internal.hpp` + `engine.cpp` + `engine_realtime.cpp`，将单体 `audio_decoder.cpp` 拆分为 `decoder_internal.hpp` + `audio_decoder.cpp` + `audio_decoder_seek.cpp`，并去重短音轨/长音轨体检内核。

### Fixed
- **4K / Integrated-GPU Waveform Stutter & Deep-Zoom 5 FPS Drop（修复 4K 核显波形跟随周期性卡顿与深缩放暴跌 5 fps）**：
  - 将波形几何绘制整体迁至 WebGL2 GPU（`TRIANGLE_STRIP` + Instanced SDF Capsule），彻底根除 Chromium Skia CPU 凹多边形三角化导致的「每 2–3 秒卡顿 1 秒、CPU 顶满 100%」以及深缩放 2 万段 `lineJoin="round"` 折线跌至 5 fps 的问题；
  - 将 `scheduleWaveformFetch()` 的清晰度命中判定由 `pxPerBucket <= 0.85` 改为与 C++ `nextPow2` 对齐的精确桶宽匹配 `curBin <= computeExpectedWaveBin(...)`，并将单屏目标列数封顶于 `4096`，消除全分辨率下的 240 Hz 重复拉取风暴。
- **Waveform Page-Follow Right-Edge Solid Block Flash（修复波形翻页跟踪播放右侧瞬时色块闪烁）**：
  - 将 C++ `Engine::sample_waveform_range` 原始采样上限由 `32,768` 提升至 **`65,536` 帧**（512 KB，附 `<= 32 samples/col` 密度保护）、包络 Mipmap 上限由 `8,192` 提升至 **`16,384` 列**（384 KB），使前端前瞻缓冲在任意采样率（含 192 kHz / 384 kHz 原始临界点）与 4K 分辨率下均能覆盖 **`1.43×–1.80×` 整页余量**；
  - 为翻页模式引入独立的 `computeWaveLookaheadSec()` 下一页预取阈值（强制常驻 `≥ 1.0×` 下一页）并在按下播放 / 切换跟随时立即静默预热下一页，彻底消除翻页瞬间右侧落入全曲粗概览 `overviewFrame` 闪出纯色块的现象（前端单测增至 **62/62 通过**）。
- **Discrete Shortcut Key-Repeat Guard（禁止长按快捷键导致离散模式高频闪烁切换）**：在 `shortcuts.ts` 中对 `Tab`、`Space`、`T`、`R`、`F`、`I/O/P`、`V/C/G/H`、`1/2/3`、`W/A/S/D/X`、`0`、`Ctrl+S`、`Esc` 等离散切换热键拦截 `ev.repeat`，仅保留缩放/平移/快进快退的连续长按响应。

---

## [1.2.6] - 2026-12-25

### Changed
- **Low-Power Waveform Playhead-Follow Rendering Overhaul（低功耗节能本波形跟随 30×+ 性能优化）**：
  - 将波形视图重构为 **双层离屏缓存架构**：`staticBgCanvas` 独立缓存背景、Y 轴刻度文字、水平网格、超 `0 dB` 淡红区与右侧 dBFS 图例（水平滚动期间 `0` 次重绘）；`waveStripCanvas` 在播放跟随与水平平移等稳定缩放跨度下将当前波形帧一次性预烘焙至世界锁定离屏条带，后续连续上百帧仅以 **单次 GPU 亚像素 `drawImage()`** 平移；
  - 新增 `web/tests/waveform-perf.test.mjs` 性能回归单测。
- **Waveform Renderer Modularization（波形渲染内核模块化拆分）**：将原 1,554 行单体 `waveform_view_layer.ts` 按职责清晰拆分为 `waveform_view_layer.ts`（双层缓存编排）、`waveform_buckets.ts`（三线性父子桶去重归约、斜边多边形与 4× Lanczos 原始折线）与 `waveform_chrome.ts`（声道配色、坐标轴、前景红线与悬停 HUD）。

### Fixed
- **Waveform Steep-Slope Aliasing & Vertical Cliff Continuity（修复中近景波形斜坡阶梯锯齿与近垂直陡崖断线）**：
  - 将多边形桶顶点由直角平顶台阶改为 **每桶 1 顶点真斜边抗锯齿丝带**（顶点数再减半，彻底消除缩放时类似无抗锯齿的阶梯锯齿感），并引入基于单段最大真实斜率 `max(slopeL, slopeR)` 的法向线宽补偿与包络内侧余量重分配，确保 89° 近垂直陡崖中段保持均匀完整线宽、零断线且绝不撑出真实 `dBFS` 极值；
  - 将原始采样抗锯齿折线（`drawRawPolylineLane`）切入阈值提前至 `samplesPerCssPx <= 6.0`，让 192 kHz 下的 `20–40 ms` 区间直接呈现逐采样点平滑曲线。

---

## [1.2.5] - 2026-12-25

### Added
- **Main Stage High-Precision Waveform View（主舞台 `Tab` 秒切高精度时域波形视图）**：
  - **零顶栏负担极简切换**：在主界面按 **`Tab`** 键或右键主图菜单即可在 **频谱图 ⇄ 波形图** 之间瞬间切换（仅在波形态右上角显示轻量悬浮返回提示，可视化快捷键弹窗同步高亮 `Tab` 键并覆盖全 8 语种），完全共享当前时间视野、播放头、A-B 选区（支持 `Ctrl/Alt` 拖拽边界与平移）、`W/A/S/D/X` 声道监听路由与所见即所得 PNG 导出；
  - **Audition 级 Peak + 渐隐 RMS 渲染与零跳变三线性 Mipmap**：C++ 核心新增 `tonemap://wave/<docId>`（`TMW1`）二进制协议与按文档常驻的 **精确分层 Peak + RMS Mipmap 金字塔**（覆盖最高 256M 帧、约 24 MB 内存封顶，192 kHz / 384 kHz 全程零抽样探针失真），配合前端 **1:1 物理设备像素世界坐标锁定多边形** 与 **三线性父子桶连续插值（`8192` 列 2× 预取）**，消除小数 DPI 暗竖纹、跟随滚动峰值呼吸抖动与全览→局部缩放切档跳变；
  - **纵向振幅缩放、±0 dBFS 红线与浮点过曝高亮**：支持 `Alt+滚轮` / `Alt+↑↓` 平滑纵向振幅缩放（`±0.001 .. ±8.0` / `-60 .. +18 dBFS`，双击纵轴复位），醒目绘制 `±1.0 (0 dBFS)` 红色虚线警戒线，浮点音频超 0 dBFS 自动留出余量并橙色高亮超限区、整型硬削波标红提示；
  - **全采样率自适应深缩放与 4× Lanczos 采样点还原**：波形最小时间跨度按 `32 / sampleRate` 自适应（48 kHz → `0.67 ms`、192 kHz → `0.17 ms`、384 kHz → `0.083 ms`），配套亚毫秒时间轴刻度（`10 µs` 级），任意采样率放大到底均可清晰观察独立 PCM 采样点与 **4× Lanczos-3 模拟插值真峰值曲线**。

### Fixed
- **Deep-Zoom Playhead Follow Velocity Lag（修复深缩放播放头跑出右边界，频谱与波形通用）**：为 `computeFollowStep` 阻尼追赶加入 **1× 播放速度前馈项** 与 `max(span * 0.12, dt * 3)` 跳变防误触发阈值，彻底消除此前 `v·τ = 85 ms` 稳态滞后导致 `< 120 ms` 深缩放视野下播放头甩出屏幕右缘且永不收敛的问题，并补全 20 ms / 50 ms 回归单测。
- **Deep-Zoom Raw Waveform Lookahead（修复波形图深缩放播放右侧纯色块闪烁）**：播放态下自动将 C++ 原始 PCM 30,000 帧预算 85% 偏向右侧前瞻预取（高达 `+450 ms`）并在余量 `< 80–150 ms` 时提前静默刷新，同时将全曲底图错峰至在途帧落地后拉取，彻底消除右边界回退粗底图闪烁。
- **Page Follow Zoom Realignment（优化翻页追踪期间放大时间轴体验）**：在翻页模式播放期间滚轮放大若将播放头推出当前视口，不再意外关闭翻页追踪，而是自动将缩放后的新页对齐至实时播放头左侧 `8%` 页首留白继续平滑追踪。

---

## [1.2.4] - 2026-12-24

### Fixed
- **Vulkan R2C Odd-Batch Trailing Leak（修复 `VkFFT` 2-for-1 奇数 batch 尾列能量泄漏）**：在 `VulkanContext::clear_r2c_unused_batches` 中，于全部 6 处 `record_r2c` 调用（STFT / Multi-Res / Wavelet / Reassigned）之前通过 `vkCmdFillBuffer` 清零未使用尾批 `[used_batches, total_batches)`，彻底消除偶数批配对读取前一块热区瓦片脏残留、经 8 倍频程 `sqrt(1024)` 逐级放大导致主频谱右下角漏出 1 像素亮橙/黄竖线的问题。
- **WebGL2 High-DPI Plot Viewport Alignment（修复高分屏主频谱右/下边缘 1 px 错位）**：将 `WebGLLayer` 视口宽高改为基于右/下边界取整后的差值（`Math.round((plot.x + plot.w) * dpr) - plotPxX`），消除小数 DPR 下 1 物理像素偏移。
- **Level Meter Channel Label Alignment（修复电平表 `L / R` 字符对齐与裁切）**：修正 `LevelMeter.svelte` 中 `L / R` 声道字母与电平指示条的垂直居中对齐及上边界溢出问题。

### Added
- **Vulkan/CPU Pixel Differential & Odd-Batch Unit Tests（补强 C++ 算法差分与边界单测）**：新增 2 组 Catch2 单测（全量 38 项），覆盖热区污染后的奇数 batch 静音尾顺序无关性、`width = 1 / 3 / 255 / 511` 极小/奇数宽度边界，以及全模式/声道/LOD 的 Vulkan GPU vs CPU 逐像素差分审计。
- **Git-Tracked Weird-Audio Fixtures & CI Regression Suite（仓库内置异常音频样本集与零依赖 CI 回归套件）**：新增 `tests/fixtures/weird_audio/`（12 份无版权合成样本，约 668 KB，涵盖 VBR MP3 / AAC / Opus / 单声道 Vorbis / 24-bit 96 kHz 超声波 FLAC / 双音轨偏移 MKV / `f32` 超 0 dBFS + `NaN/Inf` / `f64` / 5.1 六声道 / 8 kHz DC+冲激 / 50 ms 超短音频 / 57.6 s 奇数 batch LOD 1）与纯 Python 标准库脚本 `scripts/weird_samples_test.py`（39 项端到端与 GPU/CPU PNG 差分校验），并接入三平台 `.github/workflows/test.yml`。

### Changed
- **Modularized C++ Core Test Suite（C++ 核心单元测试模块化拆分）**：将原 2,324 行单体 `core_tests.cpp` 按子系统拆分为 `types_and_metrics_tests.cpp`、`dsp_stft_tests.cpp`、`dsp_wavelet_tests.cpp`、`engine_playback_tests.cpp`、`vulkan_compute_tests.cpp` 与共用 `test_helpers.hpp`，缩短增量编译时间并统一临时 WAV 构造脚手架。

---

## [1.2.3] - 2026-12-24

### Added
- **Volume Output Overexposure & Float Headroom Guard（音量滑杆内置输出过曝预警与安全边界卡片）**：
  - 将原「音频体检」卡内的超 `0 dBFS` 衰减提示迁至「播放与带通独听」音量滑杆正下方，统一按 `当前生效峰值 + 音量增益 dB` 实时判定输出余量；
  - **超 0 dBFS 浮点文件**常驻显示安全减益边界（过曝态红卡警告，安全态绿卡常驻并可随时一键对齐至最大无削波安全上限）；**16/24-bit 定点文件**正常 `≤ 100%` 零占位，一旦拉高数字增益导致预计输出冲过 `0 dBFS` 即刻弹出红卡预警与一键压回上限（卡片收起时顶部音量徽章同步标红）；
  - **带通独听智能联动**：启用带通独听时自动改用 `SelectionMetrics.bandTruePeakDbfs`（带通后实测峰值）判定，放大微弱孤立频段不再误报红卡。
- **WebGL2 Context Loss Recovery（WebGL2 上下文丢失自动恢复）**：`WebGLLayer` 与 `SpectrogramRenderer` 新增 `webglcontextlost` / `webglcontextrestored` 处理，GPU 驱动重置后自动重建着色器、VAO、色板 LUT 并重拉瓦片，避免画面永久黑屏。

### Changed
- **Low-Power / Laptop Battery-Saver Rendering Overhaul（笔记本节能模式 2D 断面与主线程 6× 流畅度飞跃）**：
  - **2D 断面 Canvas2D 合批与 LUT 化**：`drawCorrelationStrip` 由每帧 400–550 次独立 `fillStyle + fillRect` 改为 `1 × rows` 离屏 `ImageData` 单次 `putImageData + drawImage`；极光声场 `NebulaLayer` 改为 32 档预烘焙径向光晕 Sprite Atlas（每帧 `createRadialGradient` 分配降至 0）、32 桶星尘合批绘制与缓存纵向/横向 `LinearGradient` 6 档合批丝带；RTA / 相关性 / 极光统一缓存视口 `Y → Hz` 与倾斜补偿 LUT，C++ `compute_stereo_rta_spectra` 增加 `thread_local` 窗函数缓存；
  - **消除高回报率鼠标移动 1000 Hz 布局抖动**：`InputController` 与 `SlicePane` 非拖拽改用 `ev.offsetX / offsetY`、拖拽复用 `pointerdown` 缓存 rect（移动期 `getBoundingClientRect()` 降至 0 次），光标样式赋值增加去重，十字准星计算合入 `renderFrame` 且底部状态栏 DOM 读数节流至 `~30 Hz`；
  - **导览轨动态视口框与色标条缓存**：`OverviewStripLayer` 将视口琥珀框与外侧遮罩移出 `rebuildBackground()` 至动态层，彻底消除平滑跟随与缩放动画期间的 120–240 fps 全量导览背景重绘；`drawColorbar` 缓存 `1×256` 离屏色条；`StereoScopeRenderer` 缓存 3 路 2D 上下文并去除每帧 `getBoundingClientRect()`；
  - **移除历史冗余预取与 `TileLruCache` 预序列化**：移除原生 RTA 播放下无用的最精细 `LOD_max` `prefetchPlayheadTile` 与端到端废弃的 `rtaLod` 协议字段；`TileLruCache` 改为缓存序列化后的 TMT1 线缆字节（命中仅回填 4 字节 `generation_id`）。
- **Clarity-First Codebase Modularization & Dead-Code Cleanup（清晰优先的代码基线重构与演进死代码清理）**：
  - **Web 端拆解与瘦身**：统一 5 处重复频率标尺数学至 `renderer/freq_scale.ts`；从 `SpectrogramRenderer` 拆出 `PlaybackClock`、`RtaFeedController`、`SliceInteractionController`；合并悬浮卡片与 MIDI 音高拆解逻辑；从 `App.svelte`（净减 356 行）与 3 个弹窗拆出 Svelte 5 `{@attach modalDialog}`、`formatters.ts`、`export_actions.ts` 与 `prefs_store.svelte.ts`；删除 0 引用孤儿组件 `ShortcutsCard.svelte` 及全 8 语种 **296 条废弃 i18n 词条**（测试扩展至 **52/52 通过**）；
  - **C++ Core & Win32 Host 拆解**：将 2,188 行单文件 `audio_metrics.cpp` 拆入 `core/src/metrics/`（`metrics_internal.hpp`、`audio_metrics_full.cpp`、`audio_metrics_selection.cpp`、`audio_authenticity.cpp`）并去重 BS.1770 / EBU LRA / TT-DR；抽取 CPU/Vulkan 共用的 `MorletBankPlan` 与 `plan_morlet_sub_frames`；将 `win32_webview_host.cpp` 拆出 `win32_utf8.hpp`、`win32_uri_router.{hpp,cpp}` 与 `win32_dialogs.{hpp,cpp}`；移除 C++ 0 调用 `Engine::cancel_before()`、重复 `bessel_i0` / Wavelet helper、Mel 路径无用 `blend_lut`、无用 `TONEMAP_FFT_USE_VDSP` 及打包脚本硬编码个人路径。

### Fixed
- **Win32 Host STA COM & 安全加固**：UI 线程用 `req_id` 表托管 WebView2 STA `args`/`deferral` 杜绝跨线程 COM 释放，全部 WebView2 回调改捕获 `weak_ptr<AppState>` 并在退场注销事件与调用 `controller->Close()`；修复本地资源目录前缀穿越漏洞；`RpcDispatcher` 改为单次 JSON 解析路由并将 `tile.setViewport` 纳入 `try/catch`，校验 `export.png` 写盘状态与所有浮点参数 `std::isfinite`。
- **C++ Core / Playback / DSP / CLI 边界修复**：`AudioDecoder::select_stream()` 改为临时上下文原子提交并补全 seek/isolated 路径 EOF 尾帧 flush 与视频流空包计数修复；`Engine::configure()` 切流前停播并清选区缓存、`Engine::shutdown()` 确定性调用 `vk::shutdown()`；`PlaybackEngine` 去重 `seek()`、修复选区缩尾过冲、极短循环 40 Hz 同步风暴与 `played_sample_pos` 竞态；7 处 `sub_frames > 1` 左边缘补齐 `-step_samples/2` 消缝；修复 Vulkan 5.1/7.1 `Mid` 缓存键别名、`fft_size=262144` 工作组上限与 OOM `VkBuffer` 泄漏；修复 `TruePeakDetector::reset_peaks()` 预热剪枝、`SelectionFullBandCache` 切流隔离、极低采样率/NaN 防护及 CLI `render` 无符号下溢与非法数值参数崩溃。
- **前端交互与导出修复**：导出 PNG 与复制剪贴板补回 X 轴时间刻度与垂直网格线；修复 `Vectorscope` 播放期间最小化窗口后永久卡死并移除 60 Hz 死 `balance` 写入；修复 `[popover]` 菜单打开时全局快捷键穿透与工具栏方向键冲突、补全中文输入法 `ev.code` 兼容；修复 `openPath()` 失败残留旧频谱/体检数据、极光冻结态缩放/resize 变黑、`scheduleRtaFetch` 竞态及 `OverviewDock` / `InputController` `pointercancel` 卡死拖拽态。

---

## [1.2.2] - 2026-12-24

### Added
- **Playhead Follow: Smooth Lock & Page Turn（播放头追踪：平滑锁定与翻页双模式）**：
  - **顶栏一键入口与双模式快捷键**：在走带区 `[播放] [循环]` 右侧新增播放头追踪按钮，左键 / **`F`** 开关追踪，右键 / **`Shift+F`** 在 **平滑锁定**（`LocateFixed` 图标）与 **翻页模式**（`ArrowRightToLine` 图标）之间一键切换，可视化快捷键弹窗与全 8 语种悬停说明同步接入；
  - **播放控制面板专属滑杆**：在「播放与独听」卡片新增 `平滑锁定 | 翻页` 两段模式切换与 **锁定位置滑杆（`10%–90%`，默认 `30%`，双击复位）**，拖动滑杆可实时阻尼预览播放头锁定位置，全配置自动持久化；
  - **全场景无缝相机状态机**：采用自然边界限幅（全览、曲头、曲尾零跳变无缝切入）、缩放/跳转指数阻尼追赶（全览下放大平滑切入、滚轮缩放停顿缓冲、跨超长距离直切不浪费瓦片 FFT）、A-B 选区完全在视窗内时静默防抽搐；拖动顶部卷帘、手动拖拽平移时间轴或滚轮将播放头移出视野时自动干净退出追踪；
  - **240 fps 连续滚动渲染管线拆离**：将 `OverlayLayer` 底部 X 轴时间刻度与 Y 轴/网格/色标条静态离屏缓存拆离，使连续卷轴零重建静态图层与 2D 断面底图，同时在追踪播放期间将 `TileManager` 前向瓦片预取扩展至 2 块，高倍缩放卷轴依然零空块。
- **Non-Linear Smooth Viewport Zoom & Pan（240 fps 非线性阻尼平滑缩放与平移）**：
  - 新增 `ViewportAnimator`，在时间轴（滚轮 / `Alt+←→` / `- +` / 工具栏缩放 / 全览 / 框选 / 双击选区放大 / `Shift+滚轮` / `Ctrl+←→`）与频率轴（`Alt+滚轮` / 2D 面板直接滚轮 / `Alt+↑↓` / `Ctrl+↑↓` / 双击重置，覆盖 `Mel / Linear / Log` 三标尺感知空间）全面引入对数跨度与平移指数缓动（`τ = 36–48 ms`，约 `105–145 ms` 干脆收口，连续快滚倍率与平移无缝叠加）；
  - 平滑锁定播放头生效期间，缩放动画每一帧动态锁死实时 `playheadSec` 锚点像素，零顿挫零重新吸附；手动拖拽立即打断动画，并自动遵循系统 `prefers-reduced-motion` 偏好。
- **Preferences Modal（顶栏偏好设置弹窗）**：在顶栏右上角新增 `⚙` 偏好设置弹窗（`SettingsDialog`），集中收纳**全局平滑视口动画开关**、当前计算后端状态与**二次确认恢复默认设置**（零重复堆叠侧栏/右键已有选项），全配置自动持久化并覆盖 8 种语言。
- **2D Pane Frequency Wheel Zoom & Bandpass Drag Editing（2D 断面直接滚轮缩频与带通拖拽编辑）**：在 2D 频谱/声场区直接滚动滚轮联动缩放频率轴，支持 `Alt+拖拽` 直接拉出频率带通，以及按住 `Ctrl`/`Alt` 拖动已有带通的上/下边界或整体平移，键盘纵向/横向缩放同步升级为 **`Alt+↑↓`** 与 **`Alt+←→`**。
- **Layout Panel Toggle Shortcuts (`I / O / P`)**：为顶栏「导览」「断面」「面板」三个布局按钮新增 `I` / `O` / `P` 快捷键（支持输入法激活态盲按），同步高亮至可视化快捷键弹窗与全 8 语种悬停提示。
- **32-bit / 64-bit Float PCM Hardening & Calibration（`f32 / f64` 专项防护、超 0 dBFS 一键线性衰减与 71/71 校准）**：
  - **坏浮点邻近插值修复**：浮点解码出口新增 `sanitize_float_samples`，对 `NaN / ±Inf` 单点取左右均值、短坏段（`≤ 64` 样本）线性插值、长坏段或流尾平滑衰减归零，彻底阻断异常浮点污染 K-weighting IIR 状态链与声卡输出，同时向体检面板与 CLI JSON 暴露 `nonfiniteSamples` 修复计数；
  - **超 0 dBFS 语义区分与一键安全衰减**：新增 `isFloatPcm` 识别（覆盖 `pcm_f32/f64/f16/f24` 与浮点 WavPack），音频信息与体检表头明确区分整型硬削波与浮点 `超0dB`，默认保持 `0.0 dB` 单位增益直通，检测到浮点峰值超 `0 dBFS` 时提供**一键线性衰减至 `0 dB` 试听**（直接联动音量滑块，双击滑块随时恢复直通）；
  - **`f64` 位深口径与质数步长探针**：修复 `pcm_f64le` 有效位深展示（`64-bit float`）与超 `0 dBFS` 浮点探针上限，位深采样步长由 `1/16` 升级为质数 `1/17` 消除 `1/3/6 kHz @ 48/96 kHz` 周期相位混叠；`scripts/lab_calibration.py` 新增 Suite E（16 项纯合成 `f32/f64` 向量，实验室校准扩展至 **71/71 全过**）。

### Changed
- **Toolbar 4-Tier Semantic Palette & Responsive Scale Selector（顶栏四级语义配色与窄窗频率刻度下拉框）**：加载文件后「打开」按钮降为中性样式；播放（翠绿）、循环（天蓝）、播放头追踪（紫罗兰）、声像（青蓝）、泛音三态（关 / 银白悬停 / `Shift+H` 琥珀金 + 图钉）与常规视图开关（冷静银白）层次分明；窗口 `< 1024 px` 时频率刻度三按钮自动折叠为美化原生下拉选择框。
- **Zero-Jitter Tabular Telemetry & Aligned HUDs（全界面等宽防跳动对齐）**：主频谱十字准星 HUD 上下两排圆点严格垂直对齐；2D 频谱与声场悬停卡片四项读数与边框固定字符宽度（频率预留 `k` 位、音高固定 8 字符）彻底消除移动弹跳；底部状态栏移除闪烁的 `(1…)` 挂起计数并为 `LOD X` / VRAM / FPS 预留等宽列，防止右侧 `VK · GPU` 徽标水平抖动。
- **240 fps Frame-Pacing, Full Idle Sleep & GPU-Aware Memory Budgets（240 Hz 稳帧、全组件静止零功耗休眠与独显内存瘦身）**：
  - `LevelMeter` 将背景槽、刻度线、文字标尺与渐变色带离屏静态缓存（消除每帧 240 次 `createLinearGradient` + `measureText`），并在暂停衰减归零后自动停止 `rAF` 休眠；`Vectorscope` 同步接入暂停静止自动休眠；主频谱 `SpectrogramRenderer` 休眠时清零 FPS 计数（修复静止残留 `1 FPS`）；
  - 顶部 `OverviewStripLayer` 接入半像素位移脏标记跳过机制，纯播放期省去 90%+ 冗余 `1920×48` 导览轨重绘（缩放/拖拽/悬停仍保 240 Hz 零延迟）；
  - 探测到硬件 Vulkan 独显时自动收紧双端冗余瓦片缓存预算（C++ `TileLruCache` `1 GB → 256 MB`、前端 `TileManager` `512 MB → 256 MB`，核显 `384 MB / 320 MB`，纯 CPU 维持 `1 GB / 512 MB`），192 kHz 母带整机峰值内存直降逾 1 GB。

### Fixed
- **Level Meter Horizontal Resize Flicker（修复横向缩放窗口时电平表黑色闪烁）**：`ResizeObserver` 调整画布尺寸后同帧同步重绘，彻底消除拉伸窗口时的黑帧闪烁。
- **Overview Double-Click + Immediate Wheel Animation Fight（修复双击总览复位后立刻滚轮缩放动画打架）**：总览滚轮与 `focusTimePoint` 统一走 `ViewportAnimator` 目标状态机，拖拽开始即时中断旧动画并在显式过渡期暂停播放头追踪接管。
- **Slider / Dropdown Focus Trapping & Tab Focus Guard（修复拖动滑块/下拉框后焦点锁死快捷键并屏蔽主界面 Tab 跳焦点）**：所有 `<input type="range">` 滑块松手后自动归还焦点、下拉框鼠标选完即刻失焦，放行滑块聚焦态下全部全局快捷键，屏蔽主工作区 `Tab` / `Shift+Tab` 意外跳焦点，并在模态弹窗打开时隔离底层画布快捷键。

---

## [1.2.1] - 2026-12-24

### Added
- **Visual Keyboard Shortcuts & Gestures Dialog**：将右侧边栏的「快捷键与手势」卡片拆出，在顶栏语言与关于按钮之间新增独立键盘图标入口，提供按 5 大功能配色高亮的实体键盘键位图、悬停/点击组合键详情栏与鼠标/触控板手势速查网格。
- **Status Bar Live Control Hover Guide**：复用底部状态栏左下角空闲区，鼠标悬停或键盘聚焦任意按钮、开关、滑块、菜单或 2D 断面时零延迟显示多语言单行功能说明，鼠标移入频谱图时自动让位给实时坐标与 `dBFS` 读数。
- **2D Pane Vertical Frequency Pan, Alt+Wheel Freq Zoom & 3×3 Double-Click Matrix**：2D 频谱/声场区支持鼠标上下拖动平移频率视野（双击重置频率缩放），纵向频率滚轮缩放统一绑定至 **`Alt+滚轮`**（主频谱区与 2D 区同步生效）；主频谱区落地完整的 `{无辅助键, Ctrl, Alt} × {无选区, 选区外, 选区内}` 3×3 双击矩阵（选区外/无选区以当前视野新建 A-B 或 Solo，选区内 `Alt+双击` 保时间升级/收紧带通、`Ctrl+双击` 保时间降级回纯时间 A-B 且播放不断音）。

### Changed
- **Welch Linear-Power RMS Average Spectrum Unification**：将全曲体检 `compute_audio_metrics` 的 LRMS 平均谱由旧版逐帧 dB 算术平均统一升级为行业标准的 **Welch 线性功率域 RMS 平均**（与选区 `compute_selection_metrics` 及 Parseval 能量守恒完全一致，彻底消除静音段拉低 10–40 dB 与 `-2.51 dB` 噪声统计偏置）；同时在 `accumulate_stereo_env_avx2` 热循环中彻底去除逐帧 `log10`，长选区抽样上限提升至 `512` 帧。
- **UI Polish, Layout Stability & 8-Language Terminology Alignment**（响应 Issue #5）：
  - 顶栏「全览」改为通用 `Scan` 图标，语言按钮隐藏短文本（仅留地球图标与悬停提示），缓解超窄窗口挤压「面板」字样；
  - 2D 面板左下角模式切换文案改为 **`频谱 / 声场`**（`Magnitude / Panning`，8 语种对齐），`频率彩虹` → **`频率`**、`极光辉光` → **`拖尾效果 / Trail Effect`**，移除两处蓝紫渐变圆点并统一双模式右键菜单宽度；
  - 固定音频体检 `真峰值 ⇄ 峰值` 表格列宽（`table-fixed` + `tabular-nums`）消除切换跳动，声场悬停 `L / C / R` 读数等宽对齐防晃眼，A-B / Solo 顶部提示栏与角标改为半透明避免遮挡频谱；
  - 英文悬停提示 `Spectrum` 修正为 `Spectrogram`，音频体检精简冗余标题与底部小字，三段多分辨率中文去掉 `(750 / 3k)` 与全语言对齐；取消 `Ctrl+O` 打开文件快捷键避免误触。

### Fixed
- **Long-Video Selection Isolation**：将 `selection.analyze` 拆分至宿主独立可抢占取消工作线程（`selection_worker`），并为超 `512 MB` 长视频/超长音频新增零锁争用的独立只读流式解码通道 `AudioDecoder::stream_stereo_range_isolated`，彻底解决长视频选区计算阻塞或卡死播放控制的问题。
- **Short A-B Selection (`< 25 ms`) Parity**：前后端统一最小选区时长下限为 `25 ms`（新建框选、拖拽改边与 `PlaybackEngine` 三处同口径），消除 `< 15 ms` 极短选区（含 Solo）指针与实际音频表现不一致的问题。

---

## [1.2.0] - 2026-12-23

### Added
- **Aurora Spatial Spectrogram（极光空间频谱）**：
  - 将底部「2D 断面」升级为交互切换按钮（支持快捷键 **`C`**、右键菜单切换与偏好持久化），一键在 **2D 断面（RTA）** 与 **极光声场（Aurora，横轴 `L–C–R` 声像 × 纵轴 1:1 频率对齐）** 之间切换；
  - 提供专属极光右键配置菜单与底部着色快切按钮：支持 **频率彩虹** 与 **声像 L/C/R**（与主图声像热图同源左电光青 · 中暖琥珀金 · 右珊瑚洋红）双色模式、**快 / 标准 / 慢** 三档余辉衰减与 **极光辉光** 开关；
  - 采用双缓冲乒乓余辉彻底消除 240 Hz 高刷屏下的 8-bit Alpha 截断灰影，结合低能量平滑归中与全频段贯穿细丝，完整联动频率缩放、`Alt+Drag` 带通高亮、冻结（`冻结`）与悬停声像/相位读数。
- **A-B Selection-Linked 2D Slice & Local Acoustic Metrics (`selection.analyze`)**：
  - **2D 断面三态合一选区平均、紧凑包络矩阵与 Top 1/2/3 多峰标注**：2D 断面主曲线（`单线` / `L/R` / `M/S`）实现播放实时瞬态、暂停悬停频谱图即时瞬态、暂停离图或按住 `Ctrl`/`Alt` 拖动选区时自动切换为 **A-B 选区平均谱（`A-B AVG`）** 三态合一，支持 `L/R` 与 `M/S` 双线选区平均、悬停读数与 `冻结` 快照；右键菜单精简为紧凑包络矩阵（立体声分组区分峰值与 `L/R/M/S` 均值、单声道单行三键）并新增 **Top 1 / 2 / 3 多主峰自动防重叠标注**；`Alt+Drag` 拖拽扫频时同步以 `240 FPS` 绘制与频谱图 1:1 纵轴对齐的通带高亮阴影。
  - **全曲 / 选区原位同构音频体检面板**：「音频体检」升级为宽敞的 **2×2 核心指标网格（积分响度 / LRA / 波峰因数 / DR）**、常驻 5 频段能量占比彩条与 **`峰值与削波` 表（`CH | RMS | 真峰值⇄峰值 | 削波`，点击列头或数值一键切换真峰值/样本峰值）**；框选 A-B 区间时全卡原位青色高亮覆写为选区数据（`≥ 3 s` 同步计算选区 LRA / DR 及分声道 RMS 与峰值），零页面跳动。
- **Custom C++20 AVX2+FMA FFT Kernel & Zero-FFTW3 CPU Backend**：彻底移除 GPL `FFTW3` 依赖，自研 64 字节缓存行对齐的 **C++20 AVX2+FMA R2C FFT 核心**（独立 `/arch:AVX2` 编译单元 + 运行时 `__cpuid`/`XGETBV` 硬件探测；`N ≤ 4096` 走 L1 驻留 Split-Complex Stockham Radix-4/2，`N ≥ 8192` 走 Bailey 4-Step 缓存分块 + 8 列并行竖向 FFT + 8×8 寄存器转置，全阶段仅加载 `W1` 寄存器 FMA 现算 `W2/W3`），配合 **8-wide AVX2+FMA 向量化 `fft_complex_to_db` / 8× TruePeak 多相 FIR / 立体声包络归约**（4097 频点比标量提速 **12×**，全尺寸 `512..65536` R2C FFT 比 PFFFT 提速 **1.42×–1.94×**，`GPU vs CPU MAE = 0.00 u8`）；Apple 平台走原生 `Accelerate / vDSP`，老旧 x64 与非 Apple ARM 平台走 BSD `PFFFT` 无缝回退。
- **Multi-Core Selection Metrics, Full-Band Cache & Unified Playback RTA**：将选区体检与 2D 均谱合并为单遍流式扫描并按精确 `100 ms` 边界多线程分片（`Innocence.flac` 192 kHz / 233 s 全曲选区仅 **`453 ms`**、30 s 选区 **`36 ms`**，全曲体检扫描从 `4.79 s` 降至 `2.10 s` / 纯扫描 `1.45 s`）；新增单文档 `SelectionFullBandCache` 使 `Alt+Drag` 扫频跳过全频段与 FFT 重算；播放态 2D 断面与底部电平表共享单次 `TMR1` 数据源并修复选区 TT-DR 缺 `√2` AES17 系数。
- **Full-Stack Startup Prewarm & Disk `VkPipelineCache`**：后台预热补齐 `1024×1024`（Wavelet 2D 放大 halo）与 `4096×512 × 3`（STFT 2D 重分配三路）VkFFT 计划、CPU FFT `4096 / 8192` 计划以及 `16 MB / 4 MB` 持久化 Staging 缓冲；接入磁盘持久化 `VkPipelineCache`（覆盖全部自研着色器与 VkFFT），二次启动冷编译大幅加速。
- **Zero-Black-Screen Dual-Generation Tile Swap**：`TileManager` 在同文档切换声道（`W/A/S/D/X/V`）、变换算法或窗长时不再清空屏幕纹理，改为保留旧代瓦片平滑垫底并在新代瓦片就绪后逐块覆盖与统一回收，配合顶部 2 px 细亮条彻底消除切图黑屏闪烁。
- **GPU In-Shader Stereo Mixing & 192 kHz High-Rate Speedup**：Vulkan 常驻 PCM 显存池升级为立体声交错共享上传（整轨 `L/R` 仅上传一次，由 `stft_window_pad` / `morlet_window` / `pcm_mix_slice` 着色器原地混音 `L / R / Mid / Side`，`W/A/S/D/X/V` 切换实现 0 字节 PCIe 上传与 0 ms CPU 混音）；同步收紧 192 kHz 粗粒度 STFT/Multi-Res 冗余子帧并扩大 65536-pt 小波单批提交规模。
- **512 MB Multi-Entry VRAM PCM LRU Cache & 120 Hz Scope Sampling**：新增 Vulkan 设备端整曲 PCM 常驻 LRU 缓存（预算 `min(512 MB, 25% 显存)`，支持 `W/A/S/D/X` 多声道同时常驻显存，按 `≤ 16 MB` 分段上传控制主机内存，关闭文档自动回收），全部 6 条 GPU 路径（STFT / Multi-Res / Wavelet / 2D 重分配）命中后 PCIe 上行流量归零；相位示波器播放态采样上限提升至 `120 Hz`（`8 ms`）以更好适配高刷显示器。
- **Per-Frequency Phase Correlation Strip**：在 2D 频谱断面与极光声场最右侧新增常驻 1:1 像素对齐的 `8 px` 全频段相位相关性色带（`φ`，绿 `+1` → 黄 `0` → 警示红 `-1`，单声道自动隐藏、静音区平滑淡出）；底层改用 `2-FFT` 复数线性复用同时输出 `Mid/Side/Left/Right` 与分数倍频程局部交叉谱相关性（比旧 4-FFT 快 2×），并在悬停浮窗中实时联动读出鼠标所在频率的 `φ` 相关性数值。
- **Bandpass-Linked Vectorscope**：相位示波器、相关性（Correlation）与左右平衡（Balance）实时跟随 `Alt+Drag` 频带选区与 `12 / 24 / 48 dB/oct` 斜率；基于共享 Butterworth 立体声带通滤波器（`core/include/tonemap/biquad.hpp`）自动按 `~3/fc` 预热稳态消除低频启动瞬态，播放与暂停态均可实时扫频观察，并在示波器顶部留白区居中显示 `BP <f0>–<f1>` 徽章。
- **Live Selection Drag Tracking & Full-Track Quick Select**：新增 `playback.setSelectionRange` 原子边界更新与前端 `250 ms` 节流，拖拽已有 `Ctrl` / `Alt` 选区时实时同步循环范围——播放头仍在选区内时零打断继续播，拖离播放头时自动跳入新区间起点；支持 **`Ctrl + 双击频谱区`** 一键全选全曲时间范围。
- **Global 5 ms Anti-Click Ramp**：音频回调在跳转、重锚及恢复播放时自动叠加 `5 ms` 线性微淡入，消除波形阶跃咔哒声；编辑已有选区松手直接走无锁 `setSelectionRange`，彻底消除区内松手爆音。
- **Store Packaging Assets & Safe Identity Guard**：将 Microsoft Store 多语言截图（`packaging/store-shots/`）与 8 国语言商店文案（`packaging/store-listings.csv`）纳入版本控制；新增 `packaging/msix/msstore.local.example.json` 模板，改造 `scripts/package-windows.ps1` 在缺失商店身份时自动跳过 MSIX 并输出 Partner Center 恢复指引（提供 `-DevMsix` 供本地侧载测试）。

### Fixed
- 修复未开启音高吸附时钉住（PIN）泛音音高线左侧标签遗漏音分偏差（`±N¢`）的问题；对单声道音频彻底隐藏/禁用极光声场选项；重构 2D 断面右键菜单包络区布局消除亚像素错位。
- 优化 STFT 缩放自适应窗长档位：默认（Balanced）档在深度缩放时最深只缩至 `÷2`（42.7 ms），消除放大至最深 LOD 时谐波突然变粗与低频拍频颗粒感；更短的 `÷4`（21.3 ms）交由「瞬态优先（Transient）」档专享。
- 修复播放过程中按 `R` 切换循环开关或按 `Esc` 清除选区时无条件清空环形缓冲导致音频短暂卡顿的问题（改为 `RingSlot.wrap_seq` 边界采样级精确门控 + `~125 ms` 紧凑前瞻水位线，实现零静音零卡顿切换）。
- 修复 `Alt+Drag` 将频带下界拖至 `0 Hz`（纯低通）时示波器误跳过带通滤波的边界条件。

---

## [1.1.4] - 2026-12-23

### Added
- **Interactive A-B Selection & Stepless Bandpass Sweep**：新增选区四边四角拖拽缩放、拖拽实时扫频带通听诊、不打断播放进度的无缝选区编辑，以及半速/倍速双显 `0.1 BPM` 选区测量浮窗。
- **Zero-Flicker Resizing & Compact Layout**：窗口缩放同步同帧重绘零闪烁；支持最小 `740 px` 横向紧凑适配，`< 960 px` 时自动收起右侧控制面板，窄窗导入提示卡片严格居中。
- **Playback, Metering & 2D Slice Controls**：
  - `200% (+6 dB)` 分段增益音量滑块与点击自动播放开关（`clickAutoPlay`）；
  - 播放期间锁定 2D 断面、相位示波器与导览 ST LUFS 跟随播放头（暂停态恢复悬停预览）；
  - 2D 断面峰值标注开关（`showSlicePeakPin`）与 `Ctrl+滚轮` 独立纵向缩频；
  - 导览条 `Ctrl+左键` 定位并平移视野、双击坐标轴分轴重置（取消绘图区误触双击重置）；
  - 新增 `G` 网格开关、`Shift+Click` 钉住泛音与 `Esc` 泛音状态记忆、`Ctrl+方向键` 二维平移及 `← / →` 音频快退/快进；
  - 电平表刻度防重叠，关于弹窗小屏支持滚动。

### Fixed
- 修复 AB 选区末尾 `400 ms` 预读缓冲导致的按 `Esc` / `R` 取消或切循环延迟与跳回 `0` 问题。
- 修复开启选区循环后点击选区外导致播放指针瞬闪至选区外的问题。
- 修复 STFT 粗 LOD 2D 重分配回退、畸形音频流解码防护，以及 Win32 `Alt` 焦点锁死 / 标题栏失焦 / WebView2 浏览器默认快捷键泄露。

---

## [1.1.3] - 2026-12-22

### Added
- **9 Perceptual / Mastering Colormaps**：新增 `Plasma`、`Turbo` 与 `Ice` 色板，GUI 与 CLI 全链路对齐共 9 套色板。
- **50+ Audio & Video Containers**：零额外依赖扩展 FFmpeg 内置 39 种专业/发烧/影院音频扩展名及 11 种视频容器筛选，补齐 `wmalossless` / `als` / `dst` 无损编解码器识别。

### Changed
- 从 `vcpkg.json` 移除未使用的 `mp3lame` 依赖以精简静态构建。

---

## [1.1.2] - 2026-12-22

### Performance
- **1.68× Faster Full-Track Audio Audit**：全量音频体检单线程零精度损失提速（立体声 `4 → 2` FFT 频域线性复用、`TruePeakDetector` $O(1)$ 热区倒计时剪枝 + 镜像连续 FIR 环形缓冲、24-bit 全精度无分支 `fast_power_to_db`），96 kHz 4 分钟母带扫描由 `3.51 s` 降至 `2.09 s`。

### Added
- 新增 **`V`** 快捷键一键切换立体声声像彩色视图（同步全部 8 份语言包与快捷键面板）。
- Wavelet 与 STFT 独立持久化「平滑 / 2D 重分配」锐化偏好。
- 2D 频谱断面选择非零 Tilt 增益时自动联动显示竖直 `±3 dB` 目标参考走廊（精简冗余开关）。

---

## [1.1.1] - 2026-12-22

### Fixed & Hardened
- **Lifecycle & GPU Stability**：确定性 `Engine::shutdown()` 与宿主 `weak_ptr` 生命周期守卫；Vulkan 持久命令缓冲复用与 `3 s` 有限围栏超时；修复 `ensure_buf` `1.5×` 扩容；长音频 FLAC 尾部 sparse seek 校验与安全回退。
- **Playback & Async Hygiene**：首次 `Alt+Drag` 带通保留与 `doc_id` 校验；慢 RPC 移出 WebView2 UI 线程 + `scope_worker` 过期帧丢弃；短文件早到 metrics 缓冲与全路径异步序列校验；`SharedFrameCache` 引用计数独立取消。
- **Memory & Accuracy**：`TileManager` GPU VRAM + CPU 联合内存账本与 `512 MB` 硬上限；空闲 `rAF` 自动休眠；True Peak EOF FIR 延迟 flush 与完整三平台 CI 门禁。

---

## [1.1.0] - 2026-12-22

### Added
- **Vulkan GPU Compute Acceleration**：自动探测独显/核显并后台异步预热，新增 GPU Direct-FFT 稀疏粗 LOD 0/1 快路径。
- **Default 2D-Reassigned Full-Band VQT**：全频段双边界 VQT + `72 BPO` + 2D 时频重分配默认开启。
- **Spatial Monitoring & Broadcast Metering**：3 列空间声道监听矩阵与 `WASDX` 快捷键；底部对齐电平表与 2D 断面目标参考斜率线；EBU R128 LRA 与分声道峰值/削波统计。
- **Acoustic Lab Calibration**：通过 **55/55 实验室声学校准**（含官方 EBU Tech 3341/3342 100% 合规与 8× 24 抽头 Kaiser True Peak）。
- **CLI Alignment & Full-Stack Modularization**：桌面端、核心引擎与 CLI 全栈模块化重构并保持算法口径 100% 对齐。

---

## [1.0.0] - 2026-12-18

### Added
- 首个正式版本：基于 C++20 / FFmpeg / FFTW3 / WebView2 / WebGL2 的原生桌面端与独立 `tonemap` CLI。
- 支持 SSWT / Wavelet / Multi-Res / STFT 多种时频变换、Hi-Res 无损鉴伪、实时李萨如矢量示波器与 `Alt+Drag` 频带独听。
