# 前后端通信协议规范

本文档记录 **Web 前端** 与 **C++ Core / Host** 之间当前运行的通信契约，分为 **控制面（JSON-RPC）** 与 **数据面（`tonemap://` 裸二进制流）**。

---

## 1. 控制面协议（JSON-RPC）

### 1.1 消息信封与原生拖放桥
- **请求**：`{ id: number, method: string, params?: object }`
- **响应**：`{ id: number, ok: true, result: object }` 或 `{ id: number, ok: false, error: { code: string, message: string } }`
- **单向通知（Fire-and-Forget）**：`{ method: string, params?: object }`（不含 `id`，不回包）
- **事件推送**：`{ event: string, payload: object }`
- **WebView2 原生文件拖放**：前端调用 `postMessageWithAdditionalObjects({ type: "files.drop" }, files)` 将浏览器 `File` 对象发回 Win32 Host，由 C++ 提取真实本地路径后推送 `file.dropped` 事件。

### 1.2 方法清单（与 `host/src/rpc_dispatcher.cpp` 精确对齐）

| Method | 参数摘要 | 返回摘要 |
| :--- | :--- | :--- |
| `system.computeInfo` | `{}` | `ComputeBackendInfo`（`{ kind: "vulkan_discrete" \| "vulkan_integrated" \| "cpu", deviceName: string, apiVersion: string }`） |
| `tile.setViewport` | `{ docId, generationId, lod, minTx, maxTx }`（单向通知，无 `id`） | 无返回（实时中止跨缩放跳过或滑出视口的在途瓦片） |
| `dialog.openAudio` | `{ multiple?: boolean }` | `{ paths: string[] }` |
| `document.open` | `{ path: string }` | `AudioDocumentMeta`（含 `docId`, `filePath`, `title`, `artist`, `album`, `durationSec`, `sampleRate`, `channels`, `bitDepth`, `bitrate`, `codec`, `streams[]`, `initialGenerationId`, `lodLevels[]`） |
| `document.close` | `{ docId: string }` | `{ closed: boolean }` |
| `spectrogram.configure` | `{ docId: string, config: SpectrogramConfig }` | `{ generationId: number, lodLevels: LodInfo[] }` |
| `playback.play` | `{ docId: string, startSec?: number, loopRange?: [number, number] \| null, loopEnabled?: boolean }`（传 `null` 显式清除 A-B 选区） | `PlaybackClockAnchor` |
| `playback.pause` | `{ docId: string }` | `PlaybackClockAnchor` |
| `playback.seek` | `{ docId: string, timeSec: number }` | `PlaybackClockAnchor` |
| `playback.setLoopEnabled` | `{ docId: string, enabled: boolean }` | `{ ok: boolean }` |
| `playback.setSelectionRange` | `{ docId: string, startSec: number, endSec: number }`（原子更新选区循环边界，区内无缝零爆音） | `PlaybackClockAnchor` |
| `playback.setBandpass` | `{ docId: string, enabled: boolean, lowHz: number, highHz: number, slopeDb?: 12 \| 24 \| 48 }`（默认 `24`） | `{ ok: boolean }` |
| `playback.setChannelMode` | `{ channelMode: ChannelMode }` | `{ ok: boolean }` |
| `playback.setVolume` | `{ gain: number }`（UI 范围 `0.0 .. 2.0` / `200% (+6 dB)`，C++ 钳位至 `0.0 .. 2.0`） | `{ ok: boolean }` |
| `selection.analyze` | `{ docId: string, startSec: number, endSec: number, bpLowHz?: number, bpHighHz?: number, bpSlopeDb?: 12 \| 24 \| 48 }` | `SelectionMetrics`（局部 LUFS、LRA/DR [`≥ 3 s`]、TP/RMS/Crest/Clips、逐声道 `channelMetrics[]`、5 频段能量占比、带通局部指标与选区平均频谱曲线；内置单文档 `SelectionFullBandCache` 与长选区多核分片） |
| `export.png` | `{ defaultName: string, base64OrBlobPath: string }` | `{ savedPath: string }` |

> 注：`StreamInfo` 包含 `index, codec, sampleRate, channels, bitDepth, bitrate, language, title`；`LodInfo` 包含 `lod, tileWidth, tileHeight, numTiles, totalColumns, stepSec, windowSize, freqAxis ("linear" | "log" | "mel"), freqMinHz, freqMaxHz`；`PlaybackClockAnchor` 包含 `docId, playing, audioTimeSec, hostMonoMs, playbackRate`。

### 1.3 `SpectrogramConfig` 结构

```typescript
type TransformMode = "stft" | "multires" | "wavelet" | "reassigned";
type AdaptiveBias = "balanced" | "transient" | "frequency";
type WindowFunction = "hann" | "hamming" | "blackman_harris" | "kaiser" | "flat_top";
type ChannelMode = "mono_mix" | "left" | "right" | "mid" | "side" | "channel_index" | "stereo_pan";

interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  transformMode: TransformMode;       // GUI / CLI 默认 "reassigned"；C++ Core 默认回退 "stft"
  windowSize: number;                 // 128..32768（按采样率归一化默认约 85 ms）
  zeroPadFactor: 1 | 2 | 4 | 8;       // 线性总 FFT 上限 262144（>= 8192 自动输出 2048 行紧凑 Mel 瓦片）
  adaptiveWindow?: boolean;           // Per-LOD 缩放自适应 STFT / Multi-Res 窗长（GUI 默认 true）
  adaptiveBias?: AdaptiveBias;        // "balanced" | "transient" | "frequency"
  reassigned2d?: boolean;             // 2D 时频重分配（STFT / Multi-Res / Wavelet 全支持；GUI 按引擎独立记忆：Wavelet 默认 true，STFT 默认 false）
  windowFn: WindowFunction;
  kaiserBeta?: number;                // 0.5..20.0，默认 8.6
  overlapRatio: number;               // 0.5 ~ 0.9375
  waveletQ?: number;                  // 4.0..48.0（UI 提供 12 | 24 | 36 | 48，默认 24）
  waveletBinsPerOctave?: number;      // 12..96（UI 提供 48 | 72 | 96，默认 72）
  waveletVqtGamma?: number;           // 0..40 Hz，双边界 VQT 强度（UI 提供 0 | 6 | 12 | 20，默认 12）
}
```

### 1.4 Host 主动推送事件

- `file.dropped`: `{ paths: string[] }` —— 原生拖放或命令行启动传入的文件路径。
- `document.progress`: `{ docId: string, decodedRatio: number }` —— 后台全曲体检扫描进度。
- `document.metrics`: `AudioMetrics` —— 一次性推送完整体检结果：
  - `docId: string`
  - `integratedLufs`, `loudnessRangeLu`（EBU Tech 3342 LRA，单位 LU）, `truePeakDbfs`, `rmsDbfs`, `crestDb`, `drScore`, `clippedSamples`
  - `channelMetrics`: `Array<{ truePeakDbfs: number, samplePeakDbfs: number, rmsDbfs: number, clippedSamples: number }>`（逐声道 RMS、峰值与削波统计）
  - `peakSpectrumDb`, `peakSideSpectrumDb`, `peakLeftSpectrumDb`, `peakRightSpectrumDb`
  - `avgSpectrumDb`, `sideSpectrumDb`, `leftSpectrumDb`, `rightSpectrumDb`
  - `waveformPeak`, `waveformRms`（≤ 1200 格全曲波形）
  - `shortTermLufs`, `shortTermStepSec`（EBU R128 3 秒滑窗响度曲线）
  - `clippedTimesSec`（按 100 ms 合并后的削波瞬态时间戳，≤ 256 个）与平行数组 `clippedChannelMasks`（逐事件声道位掩码：`1 = L`、`2 = R`、`3 = L + R`）
  - `authenticity`: `{ verdict, isLosslessCodec, reportedBitDepth, effectiveBitDepth, unusedLsbBits, bandwidthHz, brickwallCutoffHz, brickwallDropDb, ultrasonicPeakDb }`，其中 `verdict` 取值为 `"inconclusive" | "verified_hires" | "verified_lossless" | "suspect_upsampled" | "suspect_transcode" | "suspect_padded_bits" | "lossy_native" | "low_sample_rate"`。
- `playback.sync`: `PlaybackClockAnchor` —— 播放状态与时间校准锚点。

---

## 2. 数据面协议（`tonemap://` 自定义协议）

### 2.1 应用资源路由
- `tonemap://app/<path>`：内嵌开启时读取构建生成的 `embedded_assets_generated.cpp`（并支持读取可执行文件同级 `web_dist/` 覆盖）；关闭内嵌时从 `web_dist/` 搜索路径读取；资源由 Host 封装为流返回给 WebView2。

### 2.2 频谱瓦片流（`TMT1` & `TMT2`）

请求 URI：
```text
tonemap://tile/{docId}/{generationId}/{lod}/{tileX}
```
HTTP 状态约定：`200 OK` 返回瓦片载荷；文档或索引无效返回 `404 Not Found`；过期 `generationId` 已取消返回 `410 Gone`。

固定 32 字节小端序 Header：

| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| `0..3` | `char[4]` | `magic` | `"TMT1"`（单声道 16-bit dBFS）或 `"TMT2"`（立体声声像 RGBA8） |
| `4..7` | `uint32` | `generation_id` | 当前配置代际编号 |
| `8..11` | `uint32` | `width` | 时间列数（常规 `512`） |
| `12..15` | `uint32` | `height` | 频率 Bin 数（线性 Hz / 对数 Hz / 紧凑 2048 行 Mel，由 `LodInfo.freqAxis` 指定） |
| `16..23` | `float64` | `start_sec` | 首列中心时间戳（秒） |
| `24..31` | `float64` | `step_sec` | 列间步进（秒） |

Payload 格式：
- **`TMT1`**：`uint16[width * height]`，将 `[-160, +20] dBFS` 线性量化至 `[0, 65535]`，前端按 `RG8` 上传并用 `GL_NEAREST` 采样在 Shader 内手动做双线性解码（精度 `0.00275 dB`，避免字节高/低位误插值）。
- **`TMT2`**：`uint8[width * height * 4]`（`RGBA8`），其中 `R, G` 存储 16-bit 合并能量 dBFS，`B` 存储声像位置 `0..255`（`0` = 纯左、`128` = 中置、`255` = 纯右），`A = 255`。

### 2.3 相位示波器帧流（`TMS1`）

请求 URI：
```text
tonemap://scope/{docId}/{timeMs}
tonemap://scope/{docId}/{timeMs}?bpLo={lowHz}&bpHi={highHz}&bpSlope={12|24|48}
```
当附带 `bpLo` / `bpHi` / `bpSlope` 时，后端自动按 `~3 / fc` 预热稳态并施加与播放引擎同源的 Butterworth 立体声带通滤波器后再返回隔离频段的相位波形、相关度与声像平衡。若采样窗口为空返回 `404 Not Found`；有效窗口返回固定 16 字节 Header + 立体声采样对：
- `0..3`: `"TMS1"`
- `4..7`: `uint32 count`（约 `25 ms` 窗口中的连续采样对，48 kHz 为 `1200` 对，96 kHz 为 `2400` 对，上限 `16384` 对，文件结尾可能更少）
- `8..11`: `float32 correlation`（窗口内的归一化 L/R 互相关 `ΣLR / √(ΣL²ΣR²)`，范围 `-1.0 .. +1.0`，未去除直流均值）
- `12..15`: `float32 balance`（L/R RMS 声像平衡 `-1.0 .. +1.0`）
- `16..end`: 交错 `float32[count * 2]`（`L0, R0, L1, R1, ...`）

桌面端请求完整窗口。Core API 的 `max_points` 默认 `16384`，钳位至 `[64, 16384]`，预算不足时返回窗口中心的连续片段，相关度与平衡仍由完整窗口计算。极高采样率下窗口最多 `16384` 帧。禁止跳点后直接连线，以免丢失轨迹细节。

示波器使用固定增益坐标 `X = (R − L) / 2`、`Y = (L + R) / 2`（向上为正），完整覆盖满幅 PCM，超范围浮点信号在圆形显示边界裁剪。轨迹单独绘制到离屏 Canvas，以 `90 ms` 半衰期按时间衰减。暂停定位、跳转或超过 `250 ms` 的绘制间隔会清除旧轨迹，刻度网格单独重绘。

### 2.4 立体声 RTA 与电平表帧流（`TMR1`）

请求 URI：
```text
tonemap://rta/{docId}/{timeMs}
tonemap://rta/{docId}/{timeMs}?meterOnly=1
```
若采样窗口为空返回 `404 Not Found`；前端由 `SharedFrameCache` 以 `14 ms` 去重窗口统一分发给 `LevelMeter` 与 2D `SlicePane`（播放期间 2D 断面开启时由 `SpectrogramRenderer.onPlaybackRtaFrame` 直接向 `LevelMeter` 推帧，免去二次 `TMR1` 拉取）。

小端序 Header（当前写入 **56 字节**，向后兼容仅读 48 字节的旧解析器）：

| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| `0..3` | `char[4]` | `magic` | `"TMR1"` |
| `4..7` | `uint32` | `flags` | 位掩码：`kRtaFlagStereo = 0x01`（立体声）、`kRtaFlagHasSpectrum = 0x02`（含频谱载荷）、`kRtaFlagHasSideMeter = 0x04`（Header 扩展至 56 字节，含 `peakS` / `rmsS`）、`kRtaFlagHasCorrSpectrum = 0x08`（立体声频谱尾部追加逐频点相关性曲线） |
| `8..11` | `uint32` | `bins` | 每条频谱曲线的 Bin 数（`meterOnly=1` 时为 `0`；全谱模式 `sr ≤ 96 kHz` 为 `2049`、`sr > 96 kHz` 为 `4097`） |
| `12..15` | `float32` | `nyquist_hz` | 奈奎斯特频率 `sr / 2` |
| `16..19` | `float32` | `peakL` | 居中 ~25 ms 窗口左声道线性峰值 |
| `20..23` | `float32` | `peakR` | 居中 ~25 ms 窗口右声道线性峰值 |
| `24..27` | `float32` | `rmsL` | 左声道线性 RMS |
| `28..31` | `float32` | `rmsR` | 右声道线性 RMS |
| `32..35` | `float32` | `peakM` | Mid `(L + R) / 2` 线性峰值 |
| `36..39` | `float32` | `rmsM` | Mid 线性 RMS |
| `40..43` | `float32` | `correlation` | 归一化 L/R 互相关（`-1.0 .. +1.0`） |
| `44..47` | `float32` | `balance` | L/R 能量平衡（`-1.0 .. +1.0`） |
| `48..51` | `float32` | `peakS` | 仅当 `flags & 0x04` 时存在：Side `(L − R) / 2` 线性峰值 |
| `52..55` | `float32` | `rmsS` | 仅当 `flags & 0x04` 时存在：Side 线性 RMS |

Payload 格式（仅当 `flags & 0x02` 且 `bins > 0` 时紧随 Header 之后，按 `uint16` 线性量化 `[-160, +20] dBFS` 编码）：
- **单声道**：1 条曲线 `midDb[bins]`；
- **立体声（`flags & 0x01`）**：按顺序连续存储 4 条曲线：`midDb[bins]`、`sideDb[bins]`、`leftDb[bins]`、`rightDb[bins]`；若同时置位 `flags & 0x08`，紧随其后追加 `int8[bins]`（或量化 `uint8[bins]` → `[-1, +1]`）全频段局部交叉谱相关性数组 `corrSpectrum[bins]`，供 2D 断面右侧相位相关性色带与极光声场粒子弥散复用。

### 2.5 高精度时域波形帧流（`TMW1`）

请求 URI：
```text
tonemap://wave/{docId}?t0={startSec}&t1={endSec}&cols={64..8192}&ch={channelMode}
```
由 `Engine::sample_waveform_range` 提供，服务主舞台 `Tab` 波形视图：
- 当请求区间采样数 `≤ 32768` 时直接返回连续原始 PCM（`mode = 1`），前端用于深缩放世界对齐归约、独立采样点与 4× Lanczos-3 模拟真峰值曲线还原；
- 更大跨度时按世界对齐 2 的幂采样桶返回精确 Peak + RMS 包络（`mode = 0`），命中文档内常驻分层 Mipmap 金字塔（覆盖最高 `256M` 帧，内存封顶约 `24 MB`），单次切片耗时 `< 0.05 ms`。

固定 36 字节小端序 Header：

| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| `0..3` | `char[4]` | `magic` | `"TMW1"` |
| `4` | `uint8` | `mode` | `0` = Peak/RMS 包络三元组，`1` = 连续原始 PCM 采样 |
| `5` | `uint8` | `lanes` | `1`（单声道 / Left / Right / Mid / Side）或 `2`（立体声 L/R 双轨） |
| `6` | `uint8` | `flags` | `0x01 = kWaveFlagFloatPcm`（浮点源），`0x02 = kWaveFlagHasClip`（区间含削波/超 0 dBFS） |
| `7` | `uint8` | `reserved` | 保留 `0` |
| `8..11` | `uint32` | `count` | 每轨桶数（`mode = 0`，上限 `8192`）或采样点数（`mode = 1`，上限 `32768`） |
| `12..15` | `uint32` | `sample_rate` | 音频采样率（Hz） |
| `16..23` | `float64` | `start_sec` | 返回数据首桶/首样本世界时间（秒） |
| `24..31` | `float64` | `end_sec` | 返回数据末桶/末样本世界时间（秒） |
| `32..35` | `float32` | `max_abs_peak` | 当前区间实测最大绝对峰值 |

Payload 格式（按轨连续存储）：
- `mode = 0`：每轨 `float32[count * 3]`，依次为 `(min, max, rms)` 三元组；
- `mode = 1`：每轨 `float32[count]` 连续原始 PCM 样本。

---

## 3. 播放时钟外推同步

后端为每次跳转递增无锁 `seek_epoch` 并等待首批 `2048` 帧（~42 ms）预填进环形缓冲后再启播并返回 `PlaybackClockAnchor`；播放期间每 `500 ms` 定期推送校准锚点。前端按 `hostMonoMs` 单调性丢弃迟到的旧 `playback.sync`，并在 `requestAnimationFrame` 中按 `performance.now()` 本地单调时钟平滑外推播放头位置（漂移 `< 15 ms` 半步缓动收敛，避免冷跳转回跳与抖动）。
