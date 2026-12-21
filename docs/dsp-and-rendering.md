# DSP 频谱算法、WebGL2 渲染与无损鉴定规范

本文档记录 Tonemap 当前实现的四大时频变换引擎、LOD 瓦片策略、WebGL2 渲染管线及 Hi-Res/无损提示性鉴定算法。

---

## 1. 四大时频变换引擎（`core/src/dsp.cpp` & `dsp_transforms.cpp`）

### 1.1 同步压缩 / 2D 重分配变 Q Morlet 小波（`reassigned` / SSWT + VQT，默认）
- 先构建 31 抽头零相位 Blackman-Harris FIR 2× 倍频程降采样金字塔，在 FFT 域执行 **变 Q（Variable-Q / VQT）** 复 Morlet 滤波器组：$\text{FWHM}_f(f_0) = f_0 / Q + \gamma$，支持 $Q \in \{12, 24, 36\}$、$24 / 48 / 72\text{ bins/oct}$ 以及低频 ERB 带宽下限 $\gamma \in [0, 40]\text{ Hz}$（默认 **$\gamma = 12\text{ Hz}$**，可选 `0 Hz` 经典恒 Q / `20 Hz` 底鼓瞬态增强），将 50–100 Hz 底鼓时域拖尾从 212–424 ms 锐化至 ~54–62 ms，同时在中高频保持与恒 Q 等价的对数音高分辨；
- 默认采用 **1D 同步压缩（SSWT）**：直接利用同一次 FFT 输出的相位导数计算瞬时频率，按每行精确目标能量归一化将能量沿频率轴压缩至 1 像素级细丝，并与 `6%` 原始平滑基底融合——兼顾极高谐波锐度、精准 dBFS 幅值标定与丝滑背景，无黑斑伪影；
- 可选 **2D 时频重分配（`reassigned_2d`，默认关闭）**：利用频域核导数 $dG/df_m$ 零额外 FFT 同步计算群延迟 $\hat{\tau}$ 与瞬时频率 $\hat{f}$，配套瓦片左右 `halo` 边距消缝、粗 LOD 自动退回 1D SSWT 及 `12%` 基底融合，同时将音高谐波与鼓点瞬态压至 1 px；
- 原生输出对数频率轴瓦片（`20 Hz .. 0.49·sr`），WebGL2 Shader 通过 `u_tileAxisMode / u_tileFMin / u_tileFMax` 自由重采样至 Mel / 线性 / 对数坐标。

### 1.2 变 Q / 恒 Q 复 Morlet 小波（`wavelet`）
- 与 SSWT 共用倍频程降采样金字塔与 VQT 复 Morlet 滤波器组（默认开启 $\gamma = 12\text{ Hz}$ VQT，支持一键退回 $\gamma = 0$ 经典恒 Q），保留完整时频能量包络，兼顾低频底鼓瞬态与音高平衡。

### 1.3 三段相对窗长多分辨率 STFT（`multires`）
- 作为 STFT 引擎下的可选项，以名义窗长 $W$（对应中频段 `750 Hz–3 kHz`）为基准划分 3 个频段：`< 750 Hz` 使用 `2W`、`750 Hz–3 kHz` 使用 `W`、`> 3 kHz` 使用 `W/2`（各段统一受线性 FFT 上限 `32768` 与下限 `64` 约束，并支持 `1×/2×/4×` 零填充）；
- 频段交界以 `750 Hz`（`560–1000 Hz`）与 `3 kHz`（`2250–4000 Hz`）为几何中心，采用对数频率余弦平滑过渡，兼顾低频音高分辨与底鼓/高频瞬态锐度。

### 1.4 经典固定窗 STFT（`stft`）与 Per-LOD 缩放自适应窗长
- R2C FFTW3 实现，相干增益 $G_c = \sum w[n]$ 严格幅值标定（`0 dBFS` 正弦波精确读作 `0.0 dBFS`）；默认窗长按采样率归一化至约 `85 ms`（`≤12 kHz → 1024`，`≤24 kHz → 2048`，`≤48 kHz → 4096`，`≤96 kHz → 8192`，`≤192 kHz → 16384`，`>192 kHz → 32768`）；
- **Per-LOD 缩放自适应窗长**（STFT / 三段多分辨率共用，GUI 默认开启）：直接在 `build_lod_pyramid()` 中为每一层 `LodInfo` 绑定窗长（按逻辑 CSS 视口宽度 `1200 px` 对齐可视跨度：`<0.75 s ÷4`、`0.75–3 s ÷2`、`3–20 s 1×`、`>20 s ×2`，叠加 `默认 1× / 瞬态优先 ÷2 / 频率优先 ×2` 偏好，钳位在 `128–32768`）；在保留近景谐波清晰度的同时避免高分屏 DPI 提前掉档，缩放时直接复用 `TileManager` 37% 施密特迟滞切换 LOD，**零 `generation_id` 重建、零 GPU 缓存清空、导览轨零闪烁**，并对 2D RTA 播放头预取自动保护频域精度；
- **可选 2D 时频重分配（`reassigned_2d`，默认关闭）**：基于 Auger–Flandrin 三窗 FFT（$g$、$g'$、$t\cdot g$）与帕塞瓦尔 $\text{ENBW}$ 精确标定，在纯 STFT 与三段多分辨率（统一频格按平滑权重累加防交界双影）下均支持将谐波与瞬态同步聚焦至 1 px，配套瓦片左右 `halo` 消缝、粗 LOD 自动退化 1D FSST、12% 基底融合以及 WebGL2 `dFdy` 纵向多点峰值抗闪烁采样；
- 核心层与 UI 统一支持 `128–32768` 窗长、`1×/2×/4×` 零填充（线性总 FFT 上限 `32768`，避免越过 WebGL2 `GL_MAX_TEXTURE_SIZE` 与显存预算）及 `Hann / Blackman-Harris / Kaiser / Hamming / Flat-Top` 窗函数。

---

## 2. LOD 瓦片金字塔与迟滞抗抖动

- 时间轴按 2× 步进构建金字塔，`LOD 0` 覆盖全曲概览，`LOD_max` 支持最高 `93.75%` Overlap；
- **施密特触发迟滞（`TileManager`）**：升级至更细 LOD 要求每列像素宽度 `> 1.30 px`，降级要求 `<= 0.95 px`（约 37% 死区），彻底杜绝临界缩放比例下在相邻 LOD 间来回跳变与重复计算。

---

## 3. WebGL2 Tone Mapping、声像着色与辅助视图

- **标准模式（`TMT1`）**：双线性解码 16-bit dBFS 后做 `[floorDb, ceilingDb]` 归一化与 `pow(t, gamma)`，查 256×1 1D LUT 色板（默认 `inferno`，`floorDb = -110`，`ceilingDb = 0`，`gamma = 1.0`）。
- **立体声声像模式（`TMT2`）**：由 `B` 通道声像值实时插值（WebGL2 着色器与图例使用感知加权曲线 $\lvert\text{pan}\rvert^{0.72}$ 插值 **左青蓝 `#1accfa` ↔ 中金黄 `#fab829` ↔ 右品红 `#fa478f`** 与高光白炽；CLI 无头渲染 `cli_png_render.cpp` 对齐 Tailwind 色标 `#22d3ee / #fbbf24 / #ec4899`）。
- **2D 断面图（`SliceLayer`）**：支持 `0 / +3 / +4.5 dB/oct @ 1 kHz` Tilt 倾斜校准、实时 RTA 弹道平滑（14 ms Attack / 85 ms Release）、Peak / Avg / Side 曲线与跨曲绝对频率冻结快照（Freeze）。
- **48 px 合一导览轨（`OverviewStripLayer`）**：在 `all / wave / lufs / spec` 四种模式下融合频谱缩略图、Peak/RMS 波形、EBU R128 短期 LUFS 曲线（含 `-14 LUFS` 基准线）与可点击飞跃的削波红钉。
- **实时示波器、覆盖层与色彩一致性导出**：`Vectorscope` 消费 `TMS1` 绘制 60 fps 李萨如声场与相关性计量；`OverlayLayer` 提供钢琴音高网格、泛音游标（`½f, 2f–8f`）与 `Shift/Alt+Drag` 测量尺 HUD（`Δt / Hz / BPM`、`Δf / st / oct`）；Host 启动强制 `--force-color-profile=srgb`，前端导出 PNG 自动注入 13 字节 `sRGB` Chunk 保证色彩所见即所得。

---

## 4. 音频体检与 Hi-Res / 无损提示性鉴定（`core/src/audio_metrics.cpp`）

后台单趟解码同步完成：
1. **响度与动态**：ITU-R BS.1770 K 加权积分响度（Integrated LUFS）+ 3 秒滑窗 Short-Term LUFS 曲线、4× 过采样 True Peak、TT-DR 动态范围、100 ms 合并削波瞬态时间戳。
2. **Hi-Res / 无损提示性鉴定**：
   - **原生有损编码**：直接标记为 `lossy_native`；
   - **低采样率窄带（`< 44.1 kHz`）**：物理带宽低于 CD 标准，直接标记为 `low_sample_rate`，不给予无损绿标；
   - **有效位深探针**：统计 24-bit 量化网格低 16 位活跃度，精准捕获 16-bit 补零伪装 24-bit（`suspect_padded_bits`）；
   - **砖墙切频与超声检测**：基于 2048 点平滑峰值包络扫描陡峭低通悬崖（含 44.1 kHz 升频 96 kHz 的 `20.8–26.5 kHz` 过渡带）及 `24–42 kHz` 超声能量，给出 `verified_hires` / `verified_lossless` / `suspect_upsampled` / `suspect_transcode` / `inconclusive` 提示性结论。
