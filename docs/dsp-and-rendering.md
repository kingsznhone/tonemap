# DSP 频谱算法、Vulkan 计算核心、WebGL2 渲染与计量规范

本文档记录 Tonemap 当前实现的四大时频变换引擎、全频段双边界变 Q 小波（VQT）、Vulkan Compute 硬件加速管线、超长音频多级 LOD 策略、WebGL2 与 2D 断面渲染管线，以及符合 ITU-R BS.1770-4 / EBU R128 + Tech 3342 标准的音频体检与无损鉴定算法。

---

## 1. 四大时频变换引擎（`core/src/dsp/` & `core/src/vulkan/`）

核心 DSP 已拆分为独立编译单元：`fft_backend.hpp` / `fft_backend.cpp` / `fft_avx2.cpp`（自研 64 字节缓存行对齐 C++20 AVX2+FMA R2C FFT：`N ≤ 4096` 走 Split-Complex Stockham Radix-4/2、`N ≥ 8192` 走 Bailey 4-Step 缓存分块 + 8 列并行竖向 FFT + 8×8 寄存器转置，全阶段仅加载 `W1` 寄存器 FMA 推导 `W2/W3`，配套 8-wide 向量化 `fft_complex_to_db`、`fft_power_to_db_inplace`、`true_peak_eval_7x24_avx2` 与 `accumulate_stereo_env_avx2`；Apple 平台走系统 `Accelerate/vDSP`，老 x64/非 Apple ARM 平台走 BSD `PFFFT` 回退，彻底移除 GPL `FFTW3`）、`dsp_internal.hpp`（共用 VQT 带宽公式与每线程滑窗缓存）、`dsp.cpp`（窗函数、单帧频谱与 LOD 金字塔构建）、`dsp_stft.cpp`、`dsp_multires.cpp` 与 `dsp_wavelet.cpp`；Vulkan 侧对应 `vulkan_compute.cpp`、`vulkan_context.cpp`、`vulkan_stft.cpp` 与 `vulkan_wavelet.cpp`。

### 1.1 全频段双边界变 Q Morlet 小波与 2D 重分配（`reassigned` / `wavelet`，默认 `reassigned`）
- **倍频程降采样金字塔**：构建 31 抽头零相位 Blackman-Harris 窗 Sinc 低通 FIR（$f_c = 0.225 f_s$，阻带抑制 $> 85\text{ dB}$）执行 2× 倍频程降采样（GPU 模式由 `decimate2.comp` 执行）。
- **全频段双边界变 Q（Full-Band Dual-Bounded VQT）**：
  - 参数覆盖 **$Q \in \{12, 24, 36, 48\}$**（Core 合法范围 `4..48`，默认 `24`）、**`48 / 72 / 96` bins/oct**（默认 **`72 BPO`**，Core 合法范围 `12..96`）以及 **4 档单调 VQT 强度 $\gamma \in \{0, 6, 12, 20\}\text{ Hz}$**（默认 `12 Hz`）：
    - `γ = 0 Hz`：经典恒 Q（$\text{FWHM} = f / Q$）；
    - `γ = 6 Hz`（柔和）：低频带宽下限 `6 Hz`，高频谐波上限 ~`352 Hz`（@ `Q = 24`）；
    - `γ = 12 Hz`（均衡，默认）：低频带宽下限 `12 Hz`，高频谐波上限 ~`220 Hz`（@ `Q = 24`）；
    - `γ = 20 Hz`（锐利）：低频带宽下限 `20 Hz`，高频谐波上限 ~`147 Hz`（@ `Q = 24`）。
  - **跨倍频程连续包络（`sr_oct` 连续性）**：`compute_vqt_fwhm_hz()` 通过连续安全包络
    $$\text{sr}_{\text{safe}} = \min\!\big(\text{sr},\,\max(\text{sr}_{\text{oct}},\, f / 0.165)\big), \quad \text{bw}_{\max} = \max\!\left(\text{bw}_{\text{ideal}},\,\frac{3.8\,\text{sr}_{\text{safe}}}{\max(n_{\text{oct}},\,512)}\right)$$
    计算调和双边界带宽 $\text{FWHM} = \frac{\text{raw}\cdot \text{bw}_{\max}}{\text{raw} + \text{bw}_{\max}}$（$\text{raw} = f / Q + \gamma$），在低频锐化底鼓瞬态拖尾、中频保持音乐恒 Q 分辨率、高频平滑收敛至类 STFT 谐波（消除多谐波拍频空洞），且在倍频程切换处零阶跃接缝。
- **2D 时频重分配（`reassigned_2d`，GUI 默认开启）**：利用频域核导数 $dG/df_m$ 零额外 FFT 同步计算群延迟 $\hat{\tau}$ 与瞬时频率 $\hat{f}$，按每倍频程物理时间半径 **`±45 ms`（上限 200 列 Halo）** 无缝拉聚底鼓瞬态脊线，并融合 `12%` 原始基底防噪点；粗 LOD（`sub_frames > 1`）自动退回 1D SSWT（融合 `6%` 原始平滑基底）。
- 精细步进对标自适应 STFT（默认 75% Overlap 达 `~0.24 ms/col`，深入放大至 LOD 8–9 级），在低倍频程自动按 `c == last_c` 去重复用 FFT；原生输出对数频率轴瓦片（`20 Hz .. 0.49·sr`），WebGL2 Shader 自由重采样至 Mel / 线性 / 对数坐标。

### 1.2 三段相对窗长多分辨率 STFT（`multires`）
- 以名义窗长 $W$（中频段 `750 Hz–3 kHz`）为基准划分 3 段：`< 750 Hz` 使用 `2W`、`750 Hz–3 kHz` 使用 `W`、`> 3 kHz` 使用 `W/2`（窗长钳位在 `64..32768`，支持 `1×/2×/4×/8×` 零填充，总 FFT 上限 `262144`）；
- 频段交界以 `750 Hz`（`560–1000 Hz`）与 `3 kHz`（`2250–4000 Hz`）为几何中心，采用对数频率余弦平滑过渡；完整支持平滑与 2D 重分配双模式（统一频格按平滑权重累加防交界双影）。

### 1.3 经典固定窗 STFT（`stft`）、Per-LOD 缩放自适应窗长与紧凑 Mel 瓦片
- 严格相干增益 $G_c = \sum w[n]$ 幅值标定（`0 dBFS` 正弦波精确读作 `0.0 dBFS`）；默认窗长按采样率归一化至约 `85 ms`（`≤12 kHz → 1024`，`≤24 kHz → 2048`，`≤48 kHz → 4096`，`≤96 kHz → 8192`，`≤192 kHz → 16384`，`>192 kHz → 32768`）；
- **Per-LOD 缩放自适应窗长**（STFT / 三段多分辨率共用，GUI 默认开启）：直接在 `build_lod_pyramid()` 中为每一层 `LodInfo` 绑定窗长（按逻辑 CSS 视口宽度 `1200 px` 对齐可视跨度：`<3 s ÷2`、`3–20 s 1×`、`>20 s ×2`，叠加 `Balanced 1× / Transient ÷2 / Frequency ×2` 偏好——默认最深止步于 `÷2`（42.7 ms）保持精细谐波，瞬态优先最深可达 `÷4`（21.3 ms），钳位在 `128–32768`），避免高分屏 DPI 提前缩窗与最深 LOD 突然变糙；
- **2D 时频重分配（`reassigned_2d`，GUI 默认开启）**：基于 Auger–Flandrin 三窗 FFT（$g$、$g'$、$t\cdot g$）与帕塞瓦尔 $\text{ENBW}$ 标定，CPU 侧采用每工作线程复用缓冲（`ThreadReassignScratch`，避免缩放时大块内存反复页错误）与列优先环形滑窗，GPU 侧采用分块 `VkFFT` + 标准 `atomicCompSwap` 浮点原子累加，配套瓦片左右 `halo` 消缝与 12% 基底融合；
- **紧凑 2048 行 Mel 瓦片（`FreqAxisMapping::Mel`）与 `8×` 零填充解锁**：支持 `128–32768` 窗长与 `1×/2×/4×/8×` 零填充（总 FFT 最高 **`262144`**）。当 `num_bins > 2049`（`FFT >= 8192`）时，后端通过峰值保留 `MelProjectionLut` 投影为 `512 × 2048` 紧凑 Mel 瓦片（单块固定 `<= 2 MB`），绕开 WebGL2 纹理高度与显存限制。

---

## 2. Vulkan Compute 硬件计算核心（`core/src/vulkan/`）

- **零外部依赖自动探测与异步预热**：通过 `volk` 运行期动态加载驱动（无静态 `vulkan-1.dll` 链接依赖），严格按 **原生独显（`DISCRETE_GPU`）→ 原生核显（`INTEGRATED_GPU`）→ CPU（AVX2+FMA / vDSP / PFFFT）兜底** 分级选择，过滤 `CPU`/`VIRTUAL_GPU` 及 Dozen/WARP/llvmpipe/SwiftShader 等软件层；应用启动时由 `Engine::prewarm_compute_backend()` 在后台线程异步预热设备、SPIR-V 管线与常驻缓冲。
- **9 个编译期内嵌 GLSL 450 计算着色器**（`decimate2`、`stft_window_pad`、`stft_mag_mel`、`stft_reassign_2d`、`multires_blend`、`morlet_window`、`morlet_eval`、`mel_finalize`、`pcm_mix_slice`，运行期经 `glslang` 编译为 SPIR-V 并缓存至磁盘持久化 `VkPipelineCache`）+ **`VkFFT` 批量 R2C FFT**（按 `(fft_size, batch_count, slot)` LRU 缓存计划，单批显存上限自动分块），回读 Staging Buffer 优先使用 `HOST_CACHED` 内存；并内置 `min(512 MB, 25% VRAM)` 立体声交错常驻 PCM 显存 LRU 池与着色器原地混音（`W/A/S/D/X/V` 切声道 0 字节 PCIe 上传）。
- **Vulkan GPU Direct-FFT 稀疏粗 LOD（LOD 0/1）快路径**（`vulkan_wavelet.cpp`）：
  - 当粗概览瓦片单块跨度超过 `4M` 样本（例如 4 分钟 44.1/96 kHz 曲目的 LOD 0 或数小时录播的 LOD 0/1）时，**完全跳过 10 级 FIR 倍频程降采样金字塔**，直接在 GPU 上使用居中 Tukey 窗 FFT（`≤48 kHz → 16384`，`≤96 kHz → 32768`，`>96 kHz → 65536`）求值 VQT Morlet / 1D SSWT，单块耗时仅 `~10–25 ms`；
  - 固定复用单一批次 `VkFFT` 计划（`256 / 128 / 64`）与缓存 `dir_kern` 核权重，尾块局部瓦片绝不触发冷编译；常规曲目（≤ `48 MB` 跨度）一次上传 PCM 零重打包，多小时超长录播（> `48 MB`）则走逐列稀疏直读，与 CPU 侧保持严格数值一致。
- 完整覆盖 STFT 平滑/2D、Multi-Res 平滑/2D、Wavelet Smooth / SSWT 1D / 2D 及 StereoPan；任意 GPU 异常或 `VK_ERROR_DEVICE_LOST` 自动静默回退 CPU。

---

## 3. 多小时超长音频、28 级动态 LOD 金字塔与无缝拼接

- **28 级动态 LOD 金字塔**：从最精细步进（`hop_min`）逐层 2× 抽稀直至总列数 `<= 2048`（最多 28 级，从容覆盖 24–100+ 小时录播），保证 `LOD 0` 始终 `<= 4` 块瓦片；`TileManager` 采用施密特触发迟滞（`> 1.30 px` 升级、`<= 0.95 px` 降级）消除缩放边界抖动。
- **跨瓦片水平无缝拼接**：WebGL2 片元着色器绑定相邻右瓦片 `u_nextTileTex`，通过 `texelFetch` 在瓦片最后一列与下一瓦片第 0 列间执行精确水平插值，彻底消除任意模式下的垂直瓦片接缝；2D 断面图 `sampleColumnSlice` 同步实现跨瓦片插值。

---

## 4. WebGL2 Tone Mapping、2D 断面覆盖层与辅助视图

- **标准模式（`TMT1`）**：双线性解码 16-bit dBFS（支持 `Linear` / `Log` / 紧凑 `Mel` 三种瓦片纵轴）并配合 `dFdy` 纵向多点峰值抗闪烁采样，做 `[floorDb, ceilingDb]` 归一化与 `pow(t, gamma)`，查 9 套 256×1 1D LUT 色板（`inferno` / `magma` / `plasma` / `rx_classic` / `viridis` / `turbo` / `ice` / `sox` / `grayscale`，默认 `inferno`，`floorDb = -110`，`ceilingDb = 0`，`gamma = 1.0`）。
- **立体声声像模式（`TMT2`）**：由 `B` 通道声像值实时插值（WebGL2 着色器与图例使用感知加权曲线 $\lvert\text{pan}\rvert^{0.72}$ 插值 **左青蓝 `#1accfa` ↔ 中金黄 `#fab829` ↔ 右品红 `#fa478f`** 与高光白炽；CLI 无头渲染 `cli_png_render.cpp` 对齐 Tailwind 色标 `#22d3ee / #fbbf24 / #ec4899`）。
- **响应式时间轴**：覆盖 `1 ms` 至 `24 h+` 步进梯度，`>= 1 小时` 自动切换 `H:MM:SS` 格式，结合实测文本像素宽度防重叠碰撞。
- **2D 断面图、极光声场与分析覆盖层（`slice_layer.ts` + `slice_overlays.ts` + `slice_nebula.ts`）**：
  - 支持 `0 / +1.5 / +3 / +4.5 / +6 / +7.5 dB/oct @ 1 kHz` Tilt 倾斜校准、实时 RTA 弹道平滑（14 ms Attack / 85 ms Release）、Peak / Avg / Side / L / R 曲线、**三态合一主曲线**（播放实时瞬态 / 暂停悬停频谱图即时瞬态 / 暂停离图或按住 `Ctrl`/`Alt` 拖动选区时自动切为 A-B 选区平均谱）、右缘 `8 px` **全频段相位相关性色带（`φ`）**、以及跨曲绝对频率冻结快照（Freeze）；
  - **极光空间频谱（Aurora，`slice_nebula.ts`）**：在 2D 面板内一键切换（`C`）为 `L–C–R × 频率` 空间频谱，支持频率彩虹与声像 L/C/R 双色模式、三档双缓冲乒乓无残影余辉与极光辉光开关（单声道自动隐藏禁用）；采用 32 档预烘焙径向光晕 Sprite Atlas、32 桶星尘粒子合批、缓存纵向/横向 `LinearGradient` 丝带与视口 `Y → Hz` LUT，搭配 `1 × rows` 离屏 `ImageData` 相位热力条，将单帧 Canvas2D 指令数压缩一个数量级以上；
  - **自动目标参考斜率走廊（`drawRefSlopeOverlay`）**：只要选择任意非零 Tilt 增益（`tiltDbPerOct > 0`），自动以 `refSlopeDbPerOct = -tiltDbPerOct` 锚定曲目 `500 Hz – 2 kHz` 平均能量（`computeRefSlopeAnchorDb`），绘制竖直紫色虚线目标中轴、半透明 **`±3 dB`** 音色平衡走廊以及右上角 `REF -<tilt>/oct ±3dB` 徽标（`0 dB` 时保持纯净无参考线）；
  - **Top 1 / 2 / 3 多主峰自动防重叠标注（`drawPeakAnnotation`）**：在可视频段（`≥ 20 Hz`）内自动检索主/次活动曲线最高 1–3 个局部极大峰并标注金色圆点与防重叠 `Hz · dB` 标签；
  - **断面悬停十字读数（`drawSliceHoverOverlay`）**：悬停时绘制虚线十字准星、曲线交点高亮圆与自适应避让浮窗，实时显示频率、12-TET 音高记号、曲线原始 `dBFS`、光标读数与该频点相位相关性 `φ`。
- **48 px 合一导览轨（`waveform_strip.ts`）**：在 `all / wave / lufs / spec` 四种模式下融合频谱缩略图、Peak/RMS 波形、EBU R128 短期 LUFS 曲线（含 `-14 LUFS` 基准线）与支持左右声道掩码区分的可点击飞跃削波红钉，背景几何离屏缓存避免逐帧重绘。
- **实时示波器、电平表与色彩一致性导出**：`Vectorscope` 消费 `TMS1` 绘制最高 `120 Hz`（`8 ms`）采样上限、自动联动 `Alt+Drag` 带通选区的李萨如声场与相关性计量；`LevelMeter` 在播放期间直接复用 `SpectrogramRenderer.onPlaybackRtaFrame` 推送的同帧 `TMR1` 数据呈现 Peak / RMS / Mid / Side 电平；`OverlayLayer` 提供钢琴音高网格、泛音游标（`½f, 2f–8f`，未吸附钉住态保留 `±N¢` 音分偏差）与 `Shift/Alt+Drag` 测量尺 HUD；Host 强制 `--force-color-profile=srgb`，前端导出 PNG 自动注入 13 字节 `sRGB` Chunk。

---

## 5. ITU-R BS.1770-4 / EBU R128 计量、LRA 与无损提示性鉴定（`core/src/metrics/`）

后台单趟解码同步完成所有广播计量与真伪检测：

1. **ITU-R BS.1770-4 / EBU R128 积分与短期响度**：
   - **双级 K 加权滤波器**：Stage 1（`+4 dB` 高频搁架，中心 ~`1681.97 Hz`）与 Stage 2（RLB 高通，中心 ~`38.135 Hz`）均通过双线性变换推广至任意采样率（44.1 / 48 / 96 / 192 kHz 采样率不变性实测达标）；Stage 2 严格保留 **BS.1770-4 Table 2 原始分子 `(1, -2, 1)`**，彻底消除不当除以 $a_0$ 引入的 `-0.043 dB` 系统偏差；
   - **环绕声通道加权**：5.0 声道（`L, R, C, Ls, Rs`）中 `Ls / Rs`（索引 3、4）加权 `1.41`（`+1.5 dB`）；5.1 及以上（`L, R, C, LFE, Ls, Rs...`）自动排除 `LFE`（索引 3 权重 `0.0`），`Ls / Rs` 及后置环绕（索引 `>= 4`）加权 `1.41`；
   - **双门控积分**：400 ms 重叠窗（4×100 ms 子块）经 `-70 LUFS` 绝对门与 `-10 LU` 相对门两级筛选计算 `integratedLufs`，同步输出 3 秒滑窗 `shortTermLufs` 曲线。
2. **EBU Tech 3342 响度范围（`loudnessRangeLu` / LRA）**：
   - 基于 3.0 秒滑动响度块（100 ms 步进），经 `-70 LUFS` 绝对门与 **`-20 LU` 相对门**筛选后，按线性插值分位数计算 `P95 − P10`（单位 `LU`）。
3. **8× 多相 Kaiser True Peak、逐声道指标、TT-DR 与 AVX2+FMA / 多核加速**：
   - 24 抽头 Kaiser 窗（$\beta = 6.5$）Sinc 8× 多相 FIR 插值器（7 个分数相位 `1/8 .. 7/8`），配合 **$O(1)$ 热区倒计时 Hölder $L_1$ 精确剪枝**（`hot_countdown[ch]`）、**双倍镜像连续环形缓冲**（`2 * kTaps`）、**3×8 AVX2+FMA 7 相点积核心 `true_peak_eval_7x24_avx2`** 及 **EOF 12 样本半延迟冲洗（`flush()`）**，精准捕获采样间峰值（ISP，实测官方 EBU Tech 3341 `seq-3341-15..18` 全部 `0.00 dBTP`、`seq-3341-19` `+3.01 dBTP`，全部 9 项误差 `≤ 0.13 dBTP`）；
   - 立体声 50% 重叠包络 FFT 利用 DFT 线性性仅对 `L / R` 执行 2 次自研 AVX2+FMA R2C FFT，并由 8-wide 融合核心 `accumulate_stereo_env_avx2` 原地完成 `Mid / Side / L / R` 线性功率 Welch RMS 均谱与峰值包络累加；立体声热循环采用寄存器驻留 + `memcpy` 块级喂入 + 质数 `1/17` 下采样 `std::countr_zero` 位深探针（兼容 `f32 / f64` 浮点与抗 `1/3/6 kHz` 周期相位混叠），将 192 kHz / 233 s Hi-Res 母带全曲体检压至 **`1.45 s` 冷解码 / `1.18 s` 温 RAM**（48 kHz 4 分钟常规曲目约 `0.35 s`）；
   - **长选区多核并行与全频段缓存（`compute_selection_metrics` + `SelectionFullBandCache`）**：将局部响度/真峰值与 2D 均谱 FFT 合并为单遍扫描，长选区（`≥ 262,144` 帧且命中 PCM RAM LRU）按精确 `100 ms` 子块边界切分给 `2..6` 核并行计算（192 kHz 233 s 全曲选区仅 **`453 ms`**、30 s 选区 **`36 ms`**），并缓存全频段选区结果以加速 `Alt+Drag` 扫频；
   - 输出全局与每声道 `channelMetrics[]`（`rmsDbfs`、`truePeakDbfs`、`samplePeakDbfs`、`clippedSamples`）、TT-DR 动态范围（严格遵循 AES17 `√2` 正弦标定）、以及带声道位掩码（`clippedChannelMasks[]`：`1=L, 2=R, 3=L+R`）的 100 ms 合并削波瞬态时间戳。
4. **Hi-Res / 无损提示性鉴定**：
   - 识别原生有损编码（`lossy_native`）、低采样率窄带 `< 44.1 kHz`（`low_sample_rate`）、24-bit 量化网格低 16 位活跃度探针捕获 16-bit 补零伪装（`suspect_padded_bits`），以及 2048 点平滑峰值包络砖墙低通与 `24–42 kHz` 超声能量检测，输出 `verified_hires` / `verified_lossless` / `suspect_upsampled` / `suspect_transcode` / `inconclusive`。
5. **实验室校准合规验证（`scripts/lab_calibration.py`）**：
   - 覆盖 Suite A（BS.1770-4 / EBU R128 解析测试矢量、K 加权频响、双门控、Tech 3342 LRA、8× ISP True Peak、44.1–192 kHz 采样率不变性、L/R 隔离）、Suite B（粉红噪声 `-3 dB/oct` 与布朗噪声 `-6 dB/oct` 斜率验证，以及 Vulkan GPU vs CPU 2D-VQT PNG 像素级 **`0.00` u8 MAE** 一致性）、Suite C（Hi-Res/伪无损鉴定基准）、Suite D（`materials/ebu-r128/` 官方 EBU Tech 3341 / 3342 WAV 测试集）与 Suite E（`f32 / f64` 超 0 dBFS、NaN/Inf 插值修复与真/伪浮点位深校验），全部 **71/71** 通过。
