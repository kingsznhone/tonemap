# 前后端通信协议规范

本文档记录 **Web 前端** 与 **C++ Core / Host** 之间当前运行的通信契约，分为 **控制面（JSON-RPC）** 与 **数据面（`tonemap://` 裸二进制流）**。

---

## 1. 控制面协议（JSON-RPC）

### 1.1 消息信封与原生拖放桥
- **请求**：`{ id: number, method: string, params?: object }`
- **响应**：`{ id: number, ok: true, result: object }` 或 `{ id: number, ok: false, error: { code: string, message: string } }`
- **事件推送**：`{ event: string, payload: object }`
- **WebView2 原生文件拖放**：前端调用 `postMessageWithAdditionalObjects({ type: "files.drop" }, files)` 将浏览器 `File` 对象发回 Win32 Host，由 C++ 提取真实本地路径后推送 `file.dropped` 事件。

### 1.2 方法清单

| Method | 参数摘要 | 返回摘要 |
| :--- | :--- | :--- |
| `dialog.openAudio` | `{ multiple?: boolean }` | `{ paths: string[] }` |
| `document.open` | `{ path: string }` | `AudioDocumentMeta`（含 `docId`, `filePath`, `title`, `artist`, `album`, `durationSec`, `sampleRate`, `channels`, `bitDepth`, `bitrate`, `codec`, `streams[]`, `initialGenerationId`, `lodLevels[]`） |
| `document.close` | `{ docId: string }` | `{ closed: boolean }` |
| `spectrogram.configure` | `{ docId: string, config: SpectrogramConfig }` | `{ generationId: number, lodLevels: LodInfo[] }` |
| `playback.play` | `{ docId: string, startSec?: number, loopRange?: [number, number] \| null }`（传 `null` 显式清除 A-B 循环） | `PlaybackClockAnchor` |
| `playback.pause` | `{ docId: string }` | `PlaybackClockAnchor` |
| `playback.seek` | `{ docId: string, timeSec: number }` | `PlaybackClockAnchor` |
| `playback.setBandpass` | `{ docId: string, enabled: boolean, lowHz: number, highHz: number }` | `{ ok: boolean }` |
| `playback.setVolume` | `{ gain: number }`（UI 范围 `0.0 .. 1.5`，C++ 钳位至 `0.0 .. 2.0`） | `{ ok: boolean }` |
| `export.png` | `{ defaultName: string, base64OrBlobPath: string }` | `{ savedPath: string }` |

> 注：`StreamInfo` 包含 `index, codec, sampleRate, channels, bitDepth, bitrate, language, title`；`LodInfo` 包含 `lod, tileWidth, tileHeight, numTiles, totalColumns, stepSec, freqAxis ("linear" | "log"), freqMinHz, freqMaxHz`；`PlaybackClockAnchor` 包含 `docId, playing, audioTimeSec, hostMonoMs, playbackRate`。

### 1.3 `SpectrogramConfig` 结构

```typescript
type TransformMode = "stft" | "multires" | "wavelet" | "reassigned";
type WindowFunction = "hann" | "hamming" | "blackman_harris" | "kaiser" | "flat_top";
type ChannelMode = "mono_mix" | "left" | "right" | "mid" | "side" | "channel_index" | "stereo_pan";

interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  transformMode: TransformMode;       // GUI / CLI 默认 "reassigned" (SSWT)；C++ Core 默认回退 "stft"
  windowSize: number;                 // Core 钳位 256..16384（UI 暴露 512..16384）
  zeroPadFactor: 1 | 2 | 4;
  windowFn: WindowFunction;
  kaiserBeta?: number;                // 0.5..20.0，默认 8.6
  overlapRatio: number;               // 0.5 ~ 0.9375
  waveletQ?: number;                  // 4.0..48.0（UI 提供 12 | 24 | 36）
  waveletBinsPerOctave?: number;      // 12..96（UI 提供 24 | 48 | 72）
}
```

### 1.4 Host 主动推送事件

- `file.dropped`: `{ paths: string[] }` —— 原生拖放或命令行启动传入的文件路径。
- `document.progress`: `{ docId: string, decodedRatio: number }` —— 后台全曲体检扫描进度。
- `document.metrics`: `AudioMetrics` —— 一次性推送完整体检结果：
  - `docId: string`
  - `integratedLufs`, `truePeakDbfs`, `drScore`, `clippedSamples`
  - `peakSpectrumDb`, `avgSpectrumDb`, `sideSpectrumDb`（立体声 `L−R` 平均谱）
  - `waveformPeak`, `waveformRms`（≤ 1200 格全曲波形）
  - `shortTermLufs`, `shortTermStepSec`（EBU R128 3 秒滑窗响度曲线）
  - `clippedTimesSec`（按 100 ms 合并后的削波瞬态时间戳，≤ 256 个）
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
| `12..15` | `uint32` | `height` | 频率 Bin 数（线性 Hz 或对数 Hz，由 `LodInfo.freqAxis` 指定） |
| `16..23` | `float64` | `start_sec` | 首列中心时间戳（秒） |
| `24..31` | `float64` | `step_sec` | 列间步进（秒） |

Payload 格式：
- **`TMT1`**：`uint16[width * height]`，将 `[-160, +20] dBFS` 线性量化至 `[0, 65535]`，前端按 `RG8` 上传并用 `GL_NEAREST` 采样在 Shader 内手动做双线性解码（精度 `0.00275 dB`，避免字节高/低位误插值）。
- **`TMT2`**：`uint8[width * height * 4]`（`RGBA8`），其中 `R, G` 存储 16-bit 合并能量 dBFS，`B` 存储声像位置 `0..255`（`0` = 纯左、`128` = 中置、`255` = 纯右），`A = 255`。

### 2.3 相位示波器帧流（`TMS1`）

请求 URI：
```text
tonemap://scope/{docId}/{timeMs}
```
若采样窗口为空返回 `404 Not Found`；有效窗口返回固定 16 字节 Header + 立体声采样对：
- `0..3`: `"TMS1"`
- `4..7`: `uint32 count`（约 `25 ms` 窗口中的连续采样对，48 kHz 为 `1200` 对，96 kHz 为 `2400` 对，上限 `16384` 对，文件结尾可能更少）
- `8..11`: `float32 correlation`（窗口内的归一化 L/R 互相关 `ΣLR / √(ΣL²ΣR²)`，范围 `-1.0 .. +1.0`，未去除直流均值）
- `12..15`: `float32 balance`（L/R RMS 声像平衡 `-1.0 .. +1.0`）
- `16..end`: 交错 `float32[count * 2]`（`L0, R0, L1, R1, ...`）

桌面端请求完整窗口。Core API 的 `max_points` 默认 `16384`，钳位至 `[64, 16384]`，预算不足时返回窗口中心的连续片段，相关度与平衡仍由完整窗口计算。极高采样率下窗口最多 `16384` 帧。禁止跳点后直接连线，以免丢失轨迹细节。

示波器使用固定增益坐标 `X = (R − L) / 2`、`Y = (L + R) / 2`（向上为正），完整覆盖满幅 PCM，超范围浮点信号在圆形显示边界裁剪。轨迹单独绘制到离屏 Canvas，以 `90 ms` 半衰期按时间衰减。暂停定位、跳转或超过 `250 ms` 的绘制间隔会清除旧轨迹，刻度网格单独重绘。

---

## 3. 播放时钟外推同步

后端仅在状态变更及播放期间定期（约每 `500 ms`）推送 `PlaybackClockAnchor`；前端在 `requestAnimationFrame` 中按 `performance.now()` 本地单调时钟平滑外推播放头位置，漂移 `< 15 ms` 时不做突变，超过 `15 ms` 做半步缓动收敛（`> 150 ms` 直接对齐）。
