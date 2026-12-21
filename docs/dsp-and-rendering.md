# DSP 频谱算法、Vulkan 计算核心、WebGL2 渲染与无损鉴定规范

本文档记录 Tonemap 当前实现的四大时频变换引擎、Vulkan Compute 硬件加速管线、超长音频多级 LOD 策略、WebGL2 渲染管线及 Hi-Res/无损提示性鉴定算法。

---

## 1. 四大时频变换引擎（`core/src/dsp.cpp`、`dsp_transforms.cpp`、`vulkan/vulkan_compute.cpp`）

### 1.1 2D 重分配 / 同步压缩变 Q Morlet 小波（`reassigned` / VQT + 2D，默认）
- 构建 31 抽头零相位 Blackman-Harris FIR 2× 倍频程降采样金字塔（GPU 模式在 `decimate2.comp` 上执行），在 FFT 域执行 **变 Q（Variable-Q / VQT）** 复 Morlet 滤波器组：$\text{FWHM}_f(f_0) = f_0 / Q + \gamma$，支持 $Q \in \{12, 24, 36\}$、$24 / 48 / 72\text{ bins/oct}$ 以及低频 ERB 带宽下限 $\gamma \in [0, 40]\text{ Hz}$（默认 **$\gamma = 12\text{ Hz}$**，可选 `0 Hz` 经典恒 Q / `20 Hz` 底鼓瞬态增强），将 50–100 Hz 底鼓时域拖尾从 212–424 ms 锐化至 ~54–62 ms；
- 精细步进对标自适应 STFT（默认 75% Overlap 达 `~0.24 ms/col`，支持深入放大至 LOD 8–9 级），在低倍频程自动按 `c == last_c` 去重复用 FFT，避免重复计算；
- **2D 时频重分配（`reassigned_2d`，GUI 默认开启）**：利用频域核导数 $dG/df_m$ 零额外 FFT 同步计算群延迟 $\hat{\tau}$ 与瞬时频率 $\hat{f}$，按每倍频程物理时间半径 **`±45 ms`（上限 200 列 Halo）** 无缝拉聚底鼓瞬态脊线，并融合 `12%` 原始基底防噪点；粗 LOD 自动退回 1D SSWT；
- **1D 同步压缩（SSWT）**：按每行精确目标能量归一化沿频率轴压缩至 1 px 细丝，融合 `6%` 原始平滑基底；
- 原生输出对数频率轴瓦片（`20 Hz .. 0.49·sr`），WebGL2 Shader 通过 `u_tileAxisMode / u_tileFMin / u_tileFMax` 自由重采样至 Mel / 线性 / 对数坐标。

### 1.2 变 Q / 恒 Q 复 Morlet 小波（`wavelet`）
- 与 2D/SSWT 共用倍频程降采样金字塔与 VQT 复 Morlet 滤波器组（默认开启 $\gamma = 12\text{ Hz}$ VQT，支持一键退回 $\gamma = 0$ 经典恒 Q），保留完整时频能量包络。

### 1.3 三段相对窗长多分辨率 STFT（`multires`）
- 以名义窗长 $W$（中频段 `750 Hz–3 kHz`）为基准划分 3 段：`< 750 Hz` 使用 `2W`、`750 Hz–3 kHz` 使用 `W`、`> 3 kHz` 使用 `W/2`（窗长钳位在 `64..32768`，支持 `1×/2×/4×/8×` 零填充，总 FFT 上限 `262144`）；
- 频段交界以 `750 Hz`（`560–1000 Hz`）与 `3 kHz`（`2250–4000 Hz`）为几何中心，采用对数频率余弦平滑过渡；支持平滑与 2D 重分配双模式（统一频格按平滑权重累加防交界双影）。

### 1.4 经典固定窗 STFT（`stft`）、Per-LOD 缩放自适应窗长与紧凑 Mel 瓦片
- 严格相干增益 $G_c = \sum w[n]$ 幅值标定（`0 dBFS` 正弦波精确读作 `0.0 dBFS`）；默认窗长按采样率归一化至约 `85 ms`（`≤12 kHz → 1024`，`≤24 kHz → 2048`，`≤48 kHz → 4096`，`≤96 kHz → 8192`，`≤192 kHz → 16384`，`>192 kHz → 32768`）；
- **Per-LOD 缩放自适应窗长**（STFT / 三段多分辨率共用，GUI 默认开启）：直接在 `build_lod_pyramid()` 中为每一层 `LodInfo` 绑定窗长（按逻辑 CSS 视口宽度 `1200 px` 对齐可视跨度：`<0.75 s ÷4`、`0.75–3 s ÷2`、`3–20 s 1×`、`>20 s ×2`，叠加 `默认 1× / 瞬态优先 ÷2 / 频率优先 ×2` 偏好，钳位在 `128–32768`），避免高分屏 DPI 提前缩窗；
- **2D 时频重分配（`reassigned_2d`，GUI 默认开启）**：基于 Auger–Flandrin 三窗 FFT（$g$、$g'$、$t\cdot g$）与帕塞瓦尔 $\text{ENBW}$ 标定，CPU 侧采用列优先环形滑窗缓冲（`< 5 MB` 驻留 L3 缓存），GPU 侧采用分块 `VkFFT` + 标准 `atomicCompSwap` 浮点原子累加，配套瓦片左右 `halo` 消缝与 12% 基底融合；
- **紧凑 2048 行 Mel 瓦片（`FreqAxisMapping::Mel`）与 `8×` 零填充解锁**：核心层与 UI 统一支持 `128–32768` 窗长与 `1×/2×/4×/8×` 零填充（总 FFT 最高 **`262144`**）。当 `num_bins > 2049`（`FFT >= 8192`）时，后端直接通过峰值保留 `MelProjectionLut`（低频线性插值、高频区间取最大值）投影为 `512 × 2048` 紧凑 Mel 瓦片（每块固定 `<= 2 MB`），彻底绕开 WebGL2 `GL_MAX_TEXTURE_SIZE` 与显存限制。

---

## 2. Vulkan Compute 硬件计算核心（`core/src/vulkan/`）

- **零外部依赖自动探测**：通过 `volk` 运行期动态加载驱动（无静态 `vulkan-1.dll` 链接依赖），严格按 **原生独显（`DISCRETE_GPU`）→ 原生核显（`INTEGRATED_GPU`）→ CPU（FFTW3）兜底** 分级选择，显式过滤 `CPU`/`VIRTUAL_GPU` 及 Dozen/WARP/llvmpipe/SwiftShader 等软件模拟层。
- **8 个编译期内嵌 GLSL 450 计算着色器**（运行期经 `glslang` 编译为 SPIR-V 并缓存）+ **`VkFFT` 批量 R2C FFT**（按 `(fft_size, batch_count, slot)` LRU 缓存计划，单批显存上限 `64–96 MB` 自动分块），回读 Staging Buffer 优先使用 `HOST_CACHED` 内存将 2 MB 瓦片传输压至 `0.5–1.0 ms`。
- 完整覆盖 STFT 平滑/2D、Multi-Res 平滑/2D、Wavelet Smooth / SSWT 1D / 2D 及 StereoPan；任意 GPU 异常或 `VK_ERROR_DEVICE_LOST` 立即静默回退 CPU。

---

## 3. 多小时超长音频、28 级 LOD 金字塔与无缝拼接

- **28 级 LOD 金字塔**：支持长达 24–100+ 小时音频，保证 `LOD 0` 始终 `<= 4` 块瓦片（`<= 2048` 列）；**施密特触发迟滞（`TileManager`）** 以 `> 1.30 px` 升级、`<= 0.95 px` 降级消除缩放边界抖动。
- **超长音频稀疏粗 LOD 快路径**：当单块粗概览瓦片跨度超过 `4M` 样本（`16 MB`）时，STFT / Multi-Res / Wavelet 全部自动切换至逐列稀疏直读（Wavelet 跳过多 GB 倍频程金字塔，改用 `16k–64k` 居中 Tukey FFT 直接求值 VQT/SSWT），配合 `AudioDecoder` 独立持久化 Seek 窗口直读，单块瓦片内存从数百 MB–数 GB 降至 `< 0.5 MB`。
- **跨瓦片水平无缝拼接**：WebGL2 片元着色器绑定相邻右瓦片 `u_nextTileTex`，通过 `texelFetch` 在瓦片最后一列与下一瓦片第 0 列间执行精确水平插值，彻底消除任意模式下的垂直瓦片接缝；2D 断面图 `sampleColumnSlice` 同步实现跨瓦片插值。

---

## 4. WebGL2 Tone Mapping、声像着色与辅助视图

- **标准模式（`TMT1`）**：双线性解码 16-bit dBFS（支持 `Linear` / `Log` / 紧凑 `Mel` 三种瓦片纵轴）并配合 `dFdy` 纵向多点峰值抗闪烁采样，做 `[floorDb, ceilingDb]` 归一化与 `pow(t, gamma)`，查 256×1 1D LUT 色板（默认 `inferno`，`floorDb = -110`，`ceilingDb = 0`，`gamma = 1.0`）。
- **立体声声像模式（`TMT2`）**：由 `B` 通道声像值实时插值（WebGL2 着色器与图例使用感知加权曲线 $\lvert\text{pan}\rvert^{0.72}$ 插值 **左青蓝 `#1accfa` ↔ 中金黄 `#fab829` ↔ 右品红 `#fa478f`** 与高光白炽；CLI 无头渲染 `cli_png_render.cpp` 对齐 Tailwind 色标 `#22d3ee / #fbbf24 / #ec4899`）。
- **响应式时间轴**：覆盖 `1 ms` 至 `24 h+` 步进梯度，`>= 1 小时` 自动切换 `H:MM:SS` 格式，结合实测文本像素宽度防重叠碰撞。
- **2D 断面图（`SliceLayer`）**：支持 `0 / +3 / +4.5 dB/oct @ 1 kHz` Tilt 倾斜校准、实时 RTA 弹道平滑（14 ms Attack / 85 ms Release）、Peak / Avg / Side 曲线与跨曲绝对频率冻结快照（Freeze）。
- **48 px 合一导览轨（`OverviewStripLayer`）**：在 `all / wave / lufs / spec` 四种模式下融合频谱缩略图、Peak/RMS 波形、EBU R128 短期 LUFS 曲线（含 `-14 LUFS` 基准线）与可点击飞跃的削波红钉。
- **实时示波器、覆盖层与色彩一致性导出**：`Vectorscope` 消费 `TMS1` 绘制 60 fps 李萨如声场与相关性计量；`OverlayLayer` 提供钢琴音高网格、泛音游标（`½f, 2f–8f`）与 `Shift/Alt+Drag` 测量尺 HUD（`Δt / Hz / BPM`、`Δf / st / oct`）；Host 启动强制 `--force-color-profile=srgb`，前端导出 PNG 自动注入 13 字节 `sRGB` Chunk 保证色彩所见即所得。

---

## 5. 音频体检与 Hi-Res / 无损提示性鉴定（`core/src/audio_metrics.cpp`）

后台单趟解码同步完成：
1. **响度与动态**：ITU-R BS.1770 K 加权积分响度（Integrated LUFS）+ 3 秒滑窗 Short-Term LUFS 曲线、4× 过采样 True Peak、TT-DR 动态范围、100 ms 合并削波瞬态时间戳。
2. **Hi-Res / 无损提示性鉴定**：
   - **原生有损编码**：直接标记为 `lossy_native`；
   - **低采样率窄带（`< 44.1 kHz`）**：物理带宽低于 CD 标准，直接标记为 `low_sample_rate`，不给予无损绿标；
   - **有效位深探针**：统计 24-bit 量化网格低 16 位活跃度，精准捕获 16-bit 补零伪装 24-bit（`suspect_padded_bits`）；
   - **砖墙切频与超声检测**：基于 2048 点平滑峰值包络扫描陡峭低通悬崖（含 44.1 kHz 升频 96 kHz 的 `20.8–26.5 kHz` 过渡带）及 `24–42 kHz` 超声能量，给出 `verified_hires` / `verified_lossless` / `suspect_upsampled` / `suspect_transcode` / `inconclusive` 提示性结论。
