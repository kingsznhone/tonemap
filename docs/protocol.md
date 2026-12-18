# 前后端通信协议规范

本文档记录 **Web 前端** 与 **C++ Core / Host** 之间当前运行的通信契约，分为 **控制面（JSON-RPC）** 与 **数据面（`tonemap://` 裸二进制流）**。

---

## 1. 控制面协议（JSON-RPC）

### 1.1 方法清单

| Method | 参数摘要 | 返回摘要 |
| :--- | :--- | :--- |
| `dialog.openAudio` | `{ multiple?: boolean }` | `{ paths: string[] }` |
| `document.open` | `{ path: string }` | `AudioDocumentMeta`（含 `docId`, `durationSec`, `sampleRate`, `channels`, `codec`, `bitDepth`, `bitrate`, `streams`, `initialGenerationId`, `lodLevels`） |
| `document.close` | `{ docId: string }` | `{ closed: boolean }` |
| `spectrogram.configure` | `{ docId: string, config: SpectrogramConfig }` | `{ generationId: number, lodLevels: LodInfo[] }` |
| `spectrogram.cancel` | `{ docId: string, beforeGenerationId: number }` | `{ cancelledJobs: number }` |
| `playback.play` | `{ docId: string, startSec?: number, loopRange?: [number, number] \| null }` | `PlaybackClockAnchor` |
| `playback.pause` | `{ docId: string }` | `PlaybackClockAnchor` |
| `playback.seek` | `{ docId: string, timeSec: number }` | `PlaybackClockAnchor` |
| `playback.setBandpass` | `{ docId: string, enabled: boolean, lowHz: number, highHz: number }` | `{ ok: boolean }` |
| `playback.setVolume` | `{ volume: number }`（`0.0 .. 1.5`） | `{ ok: boolean }` |
| `export.png` | `{ defaultName: string, dataUrl: string }` | `{ savedPath: string }` |

### 1.2 `SpectrogramConfig` 结构

```typescript
type TransformMode = "stft" | "multires" | "wavelet" | "reassigned";
type WindowFunction = "hann" | "hamming" | "blackman_harris" | "kaiser" | "flat_top";
type ChannelMode = "mono_mix" | "left" | "right" | "mid" | "side" | "channel_index" | "stereo_pan";

interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  transformMode: TransformMode;       // 默认 "reassigned" (SSWT)
  windowSize: number;                 // 512..16384 (STFT)
  zeroPadFactor: 1 | 2 | 4;
  windowFn: WindowFunction;
  kaiserBeta?: number;                // 默认 8.6
  overlapRatio: number;               // 0.5 ~ 0.9375
  waveletQ?: number;                  // 12 | 24 | 36 (Wavelet / SSWT)
  waveletBinsPerOctave?: number;      // 24 | 48 | 72 (Wavelet / SSWT)
}
```

### 1.3 Host 主动推送事件

- `file.dropped`: `{ paths: string[] }` —— 原生拖放或命令行启动传入的文件路径。
- `document.progress`: `{ docId: string, decodedRatio: number }` —— 后台全曲体检扫描进度。
- `document.metrics`: `AudioMetrics` —— 一次性推送完整体检结果：
  - `integratedLufs`, `truePeakDbfs`, `drScore`, `clippedSamples`
  - `peakSpectrumDb`, `avgSpectrumDb`, `sideSpectrumDb`（立体声 `L−R` 平均谱）
  - `waveformPeak`, `waveformRms`（≤ 1200 格全曲波形）
  - `shortTermLufs`, `shortTermStepSec`（EBU R128 3 秒滑窗响度曲线）
  - `clippedTimesSec`（按 100 ms 合并后的削波瞬态时间戳，≤ 256 个）
  - `authenticity`: `{ verdict, isLosslessCodec, reportedBitDepth, effectiveBitDepth, unusedLsbBits, bandwidthHz, brickwallCutoffHz, brickwallDropDb, ultrasonicPeakDb }`
- `playback.sync`: `PlaybackClockAnchor` —— 播放状态与时间校准锚点。

---

## 2. 数据面协议（`tonemap://` 自定义协议）

### 2.1 应用资源路由
- `tonemap://app/<path>`：优先读取可执行文件同级 `web_dist/`（开发热替换），否则零拷贝读取内嵌于二进制的 `embedded_assets_generated.cpp`。

### 2.2 频谱瓦片流（`TMT1` & `TMT2`）

请求 URI：
```text
tonemap://tile/{docId}/{generationId}/{lod}/{tileX}
```
固定 32 字节小端序 Header：

| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| `0..3` | `char[4]` | `magic` | `"TMT1"`（单声道 16-bit dBFS）或 `"TMT2"`（立体声声像 RGBA8） |
| `4..7` | `uint32` | `generation_id` | 过期任务返回 `410 Gone` |
| `8..11` | `uint32` | `width` | 时间列数（常规 `512`） |
| `12..15` | `uint32` | `height` | 频率 Bin 数（线性 Hz 或对数 Hz，由 `LodInfo.freqAxis` 指定） |
| `16..23` | `float64` | `start_sec` | 首列中心时间戳（秒） |
| `24..31` | `float64` | `step_sec` | 列间步进（秒） |

Payload 格式：
- **`TMT1`**：`uint16[width * height]`，将 `[-160, +20] dBFS` 线性量化至 `[0, 65535]`，前端按 `RG8` 上传并在 Shader 内双线性解码（精度 `0.00275 dB`，零 WebGL 扩展依赖）。
- **`TMT2`**：`uint8[width * height * 4]`（`RGBA8`），其中 `R, G` 存储 16-bit 合并能量 dBFS，`B` 存储声像位置 `0..255`（`0` = 纯左、`128` = 中置、`255` = 纯右），`A = 255`。

### 2.3 相位示波器帧流（`TMS1`）

请求 URI：
```text
tonemap://scope/{docId}/{timeMs}
```
固定 16 字节 Header + 立体声采样对：
- `0..3`: `"TMS1"`
- `4..7`: `uint32 count`（默认 `512` 对样本）
- `8..11`: `float32 correlation`（相位相关性 `-1.0 .. +1.0`）
- `12..15`: `uint32 channels`
- `16..end`: 交错 `float32[count * 2]`（`L0, R0, L1, R1, ...`）

---

## 3. 播放时钟外推同步

后端仅在状态变更及播放期间定期推送 `PlaybackClockAnchor`；前端在 `requestAnimationFrame` 中按本地单调时钟平滑外推播放头位置，误差 `< 15 ms` 时做半步缓动收敛。
