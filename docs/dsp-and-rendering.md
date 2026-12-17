# DSP 频谱算法与 WebGL2 渲染规范

本文档规定 Tonemap 的 STFT / 多级瓦片金字塔数学细节、频率坐标映射与 GPU 色调映射（Tone Mapping）渲染管线。

---

## 1. STFT 与幅值标定（Calibration）

为了确保不同窗函数与不同窗长下的 `dBFS` 读数具有严格物理一致性（例如 `0 dBFS` 满幅正弦波在频谱峰值上精确读作 `0.0 dBFS`）：

1. **窗函数归一化（Coherent Gain Compensation）**：
   设物理窗长为 $N_w$，窗序列为 $w[n]$（$n = 0, \dots, N_w - 1$），定义相干增益：
   $$G_c = \sum_{n=0}^{N_w - 1} w[n]$$
2. **零填充（Zero-Padding）**：
   FFT 点数 $N_{\text{fft}} = N_w \cdot Z$（$Z \in \{1, 2, 4\}$）。实数输入 $x[n] \cdot w[n]$ 末尾补零至 $N_{\text{fft}}$，送入 `R2C`（Real-to-Complex）FFT，仅计算前 $K = N_{\text{fft}}/2 + 1$ 个非负频率 Bin。
3. **单边谱 dBFS 转换**：
   - 对于中间频点 $k \in [1, K - 2]$（单边谱能量加倍）：
     $$A[k] = \frac{2 \cdot |X[k]|}{G_c}$$
   - 对于 DC ($k = 0$) 与 Nyquist ($k = K - 1$)：
     $$A[k] = \frac{|X[k]|}{G_c}$$
   - 转换为对数分贝：
     $$L_{\text{dB}}[k] = 20 \log_{10}\!\left(\max(A[k], 10^{-8})\right)$$
     下限钳位在 `-160.0 dBFS`，避免 `log(0)` 产生 `-Inf/NaN`。

### 支持的窗函数

| 标识 | 特点与典型用途 |
| :--- | :--- |
| `hann`（默认） | 主瓣宽度与旁瓣衰减均衡（-31.5 dB 旁瓣，快速滚降），通用音乐分析首选 |
| `blackman_harris` | 4 项 Blackman-Harris，极低旁瓣（-92 dB），排查微弱底噪、高频失真与真假无损切频神器 |
| `kaiser` | 可调形状参数 $\beta$（默认 `8.6`，约 -60 dB 旁瓣；最高可设 `14.0`），兼顾分辨率与动态范围 |
| `hamming` | 窄主瓣，传统语音与频谱对比 |
| `flat_top` | 主瓣平坦，正弦幅值测量误差 `< 0.02 dB`，精密校准专用 |

---

## 2. 瓦片金字塔（LOD）与自适应高密度重算

### 2.1 金字塔层级定义

不同于地图的二维四叉树，频谱瓦片在**频率方向（纵轴）完整保留单次 FFT 的所有 Bin**（因为纵轴像素通常只有 513~2049，一次即可全部涵盖），只在**时间方向（横轴）按 2 倍步进构建一维金字塔**：

- 设基础帧步长由最精细层（`LOD_max`）决定，例如：
  $$\text{hop}_{\min} = \max\!\left(16,\ \lfloor N_w \cdot (1 - \text{overlap}_{\max}) \rfloor\right)$$
  （当 `windowSize = 2048`、`overlap = 93.75%` 时，$\text{hop}_{\min} = 128$ 采样点，在 44.1kHz 下时间步进仅 `2.9 ms`！）
- 向上每降一级 LOD，单列代表的时间跨度翻倍（`step_sec(lod - 1) = 2 * step_sec(lod)`），直至 `LOD 0` 能用 `2 ~ 4` 张 `512` 宽瓦片完整覆盖整首音频。

### 2.2 粗层级（概览层）的防漏峰聚合（Max-Pooling）

在概览层级（当每列时间跨度远大于单个窗长时）：
- **禁止**只按稀疏间隔跳采单帧 STFT——那样容易漏掉极短的瞬态鼓点、爆音（Click）或削波脉冲。
- **策略**：在 `LOD 0` / 中低层级，若每像素时间跨度 $> 2 \times \text{hop}$，采用**微步长子采样取最大值（Peak Max-Pooling）**或由相邻高一层级向下归约取 `max(left, right)`，确保即使缩到全曲总览，任何瞬态尖峰依然清晰可见。

### 2.3 渲染侧无缝替换策略

1. 打开文件后，前端优先请求 `LOD 0`（通常仅 2~4 张瓦片，总计 `< 2 MB`，约 50~150 ms 内全曲出图）。
2. 当用户放大局部视口时：
   - 计算当前屏幕 1 物理像素对应的秒数 `secPerPx`，选定满足 `step_sec <= secPerPx` 的最合适 `targetLod`。
   - 渲染器立刻用已缓存的较粗层瓦片拉伸渲染当前帧（保证 120fps 跟手零卡顿），同时异步并发拉取 `targetLod` 的可见瓦片，就绪后无缝覆盖。

---

## 3. 频率轴映射（WebGL2 Shader 实时重采样）

瓦片在显存中始终按**线性频率 Bin**存储。Shader 根据用户选择的坐标模式，将屏幕纵轴归一化坐标 $v \in [0, 1]$ 反向映射到物理频率 $f \in [f_{\min}, f_{\max}]$，再换算为纹理纵坐标 $u_y = f / f_{\text{Nyquist}}$：

1. **线性刻度（Linear）**：
   $$f(v) = f_{\min} + v \cdot (f_{\max} - f_{\min})$$
   适合检查 16 kHz / 20 kHz 无损砖墙截止线。
2. **对数刻度（Log / Octave，默认下限 20 Hz）**：
   $$f(v) = f_{\min} \cdot \left(\frac{f_{\max}}{f_{\min}}\right)^v$$
   让每个八度（Octave）占据完全相同的像素高度，可叠加钢琴琴键标尺与音名网格（C1–C8）。
3. **Mel 听觉刻度**：
   $$m(f) = 2595 \log_{10}\!\left(1 + \frac{f}{700}\right)$$
   按 $m$ 线性插值后再反解 $f(m)$，贴合人耳对中低频与高频的综合感知权重。

> **进阶规划（v0.3+）**：在低频对数视图中提供 **多分辨率 STFT（Multi-Resolution）** 与 **CQT（恒 Q 变换）** 可选模式，在低频段（< 1 kHz）自动使用更长窗（如 8192/16384 点）并与高频短窗结果平滑融合，打破固定窗长的时频测不准妥协。

---

## 4. GPU Tone Mapping 与色板系统

Tonemap 的命名核心即来源于此管线——在 Fragment Shader 中完成：

```glsl
// 1. 采样并解码 16-bit 原始 dB 值（附带手动双线性插值消除锯齿）
float db = sampleTileDbBilinear(u_tileTex, texCoord, u_texSize);

// 2. Tone Mapping：动态范围裁剪 + Gamma 对比度曲线
float t = clamp((db - u_floorDb) / max(u_ceilingDb - u_floorDb, 1.0), 0.0, 1.0);
t = pow(t, u_gamma);

// 3. 1D LUT 色板查表 (256x1 RGBA8 纹理，支持线性插值)
vec4 color = texture(u_colormapLut, vec2(t, 0.5));
```

### 内置色板（1D LUT）

所有色板均作为 256 级高精度控制点预设内置于前端，支持未来用户导入自定义梯度：

1. **`inferno`（默认推荐）**：感知均匀、黑→紫→橙→亮黄，暗部底噪干净、亮部泛音通透。
2. **`magma`**：偏柔和紫粉到乳白，长时间盯屏不刺眼。
3. **`rx_classic`**：致敬 iZotope RX 经典配色（深黑蓝→暗紫→炽橙→白金），音频后期用户肌肉记忆最顺手。
4. **`viridis`**：蓝绿黄，**对红绿色盲极度友好**且感知均匀。
5. **`sox`**：致敬 SoX / Spek 经典风格，方便老用户对照判断。
6. **`grayscale`**：纯黑到纯白高对比灰度，适合学术论文截图或黑白打印。

### 默认动态范围参数
- `floorDb`: `-120.0 dBFS`（可实时拖动范围 `-160.0` ~ `-30.0 dBFS`）
- `ceilingDb`: `0.0 dBFS`（可实时拖动范围 `-40.0` ~ `+12.0 dBFS`）
- `gamma`: `1.0`（可实时拖动范围 `0.3` ~ `3.0`）
