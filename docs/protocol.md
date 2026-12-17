# 前后端通信协议规范

本文档定义 **Web 前端** 与 **C++ Core/Host** 之间的完整通信契约。协议严格拆分为 **控制面（JSON-RPC 2.0 风格）** 与 **数据面（自定义协议裸二进制流）**。

---

## 1. 控制面协议（Control Plane）

控制面仅承载低频指令、参数配置、元数据与状态事件，采用轻量 JSON 消息通过原生 WebView Bridge 收发。

### 1.1 请求 / 响应信封

```typescript
interface RpcRequest<T = unknown> {
  id: number;            // 单调递增请求 ID
  method: string;        // 形如 "document.open", "playback.seek"
  params: T;
}

interface RpcResponse<T = unknown> {
  id: number;
  ok: boolean;
  result?: T;
  error?: {
    code: string;        // 机器可读错误码，如 "DECODE_FAILED", "CANCELLED"
    message: string;
  };
}

interface HostEvent<T = unknown> {
  event: string;         // 服务端主动推送，如 "document.metrics", "playback.sync"
  payload: T;
}
```

### 1.2 核心方法清单（MVP & v0.2）

| Method | 参数摘要 | 返回摘要 |
| :--- | :--- | :--- |
| `dialog.openAudio` | `{ multiple?: boolean }` | `{ paths: string[] }`（调用系统原生文件框） |
| `document.open` | `{ path: string }` | `AudioDocumentMeta`（含 `docId`, `durationSec`, `sampleRate`, `channels`, `codec`, `bitDepth`, `bitrate`, `streams`, `initialGenerationId`） |
| `document.close` | `{ docId: string }` | `{ closed: boolean }`（释放解码器与 LRU 缓存） |
| `spectrogram.configure` | `{ docId: string, config: SpectrogramConfig }` | `{ generationId: number, lodLevels: LodInfo[] }` |
| `spectrogram.cancel` | `{ docId: string, beforeGenerationId: number }` | `{ cancelledJobs: number }` |
| `playback.play` | `{ docId: string, startSec?: number, loopRange?: [number, number] }` | `PlaybackClockAnchor` |
| `playback.pause` | `{ docId: string }` | `PlaybackClockAnchor` |
| `playback.seek` | `{ docId: string, timeSec: number }` | `PlaybackClockAnchor` |
| `playback.setBandpass` | `{ docId: string, enabled: boolean, lowHz: number, highHz: number }` | `{ ok: boolean }`（用于频段独听） |
| `export.png` | `{ defaultName: string, base64OrBlobPath: string }` | `{ savedPath: string }` |

### 1.3 `SpectrogramConfig` 结构定义

```typescript
type WindowFunction =
  | "hann"
  | "hamming"
  | "blackman_harris"
  | "kaiser"
  | "flat_top";

type ChannelMode =
  | "mono_mix"
  | "left"
  | "right"
  | "mid"
  | "side"
  | "channel_index";

interface SpectrogramConfig {
  streamIndex: number;          // 多音轨文件选择
  channelMode: ChannelMode;
  channelIndex?: number;        // channelMode === "channel_index" 时生效
  windowSize: number;           // 物理窗长: 256 | 512 | 1024 | 2048 | 4096 | 8192 | 16384
  zeroPadFactor: 1 | 2 | 4;     // FFT 点数 = windowSize * zeroPadFactor
  windowFn: WindowFunction;
  kaiserBeta?: number;          // windowFn === "kaiser" 时有效，默认 8.6
  overlapRatio: number;         // 基础重叠率: 0.5 ~ 0.9375 (放大高层级 LOD 可自动加密)
}
```

### 1.4 服务端推送事件（Host -> Web）

- `file.dropped`: `{ paths: string[] }` —— 原生窗口截获外部拖入文件。
- `document.progress`: `{ docId: string, decodedRatio: number }` —— 超长文件后台索引/预解码进度。
- `document.metrics`: `{ docId: string, integratedLufs: number, truePeakDbfs: number, drScore: number, clippedSamples: number, peakSpectrumDb?: number[] }` —— 后台全曲体检结果。
- `playback.sync`: `PlaybackClockAnchor` —— 播放状态变更或低频漂移校准锚点。

---

## 2. 数据面协议（Data Plane — `tonemap://` 瓦片流）

所有频谱矩阵均通过三端原生 WebView 拦截的自定义协议获取，**禁止 Base64 编码或 JSON 数组序列化**。

### 2.1 瓦片请求 URI 规范

```text
tonemap://tile/{docId}/{generationId}/{lod}/{tileX}
```

- `docId`: 文档句柄 ID。
- `generationId`: 由 `spectrogram.configure` 返回的单调递增版本号；若与当前最新版本号不一致，后端立即返回 `HTTP 410 Gone` / 空体取消，前端丢弃。
- `lod`: 缩放层级（`0` 为全曲最粗概览，数值越大时间分辨率越高，详见 `dsp-and-rendering.md`）。
- `tileX`: 该层级下的横向时间瓦片索引（从 `0` 开始）。

### 2.2 瓦片二进制包格式（Little-Endian）

每张瓦片由 **32 字节固定头（Header） + 紧凑像素体（Payload）** 组成，确保 `Float64/Uint32` 对齐：

| 偏移 (Bytes) | 类型 | 字段名 | 说明 |
| :--- | :--- | :--- | :--- |
| `0..3` | `char[4]` | `magic` | 固定 ASCII `"TMT1"`（Tonemap Tile v1） |
| `4..7` | `uint32` | `generation_id` | 对应任务版本号（防乱序校验） |
| `8..11` | `uint32` | `width` | 时间帧数（横轴像素宽，标准为 `512`，末片可能 `< 512`） |
| `12..15` | `uint32` | `height` | 频率 Bin 数（`fftSize / 2 + 1`，不含 DC 或含 DC 见约定：含 DC 到 Nyquist） |
| `16..23` | `float64` | `start_sec` | 本瓦片首帧中心对应的音频时间戳（秒） |
| `24..31` | `float64` | `step_sec` | 相邻两帧的时间步进（秒，`hopSamples / sampleRate`） |
| `32..end` | `uint16[width * height]` | `data` | 行主序或列主序约定：**行主序 `y * width + x`**（`y = 0` 为 `0 Hz`，`y = height - 1` 为 Nyquist），直接可上传至 WebGL2 `texImage2D` |

### 2.3 16-bit 量化与 WebGL2 `RG8` 零扩展解码规范

为了在 Windows (WebView2) / macOS (WKWebView) / Ubuntu (WebKitGTK) 三端 **100% 避开 `EXT_texture_norm16` 或浮点纹理扩展差异**：

- **量化范围**：固定映射 `DB_MIN = -160.0 dBFS` 到 `DB_MAX = +20.0 dBFS`（跨度 `180.0 dB`）。
- **编码（C++ Core）**：
  ```cpp
  constexpr float kDbMin = -160.0f;
  constexpr float kDbRange = 180.0f;
  uint16_t encode_db(float db) {
      float norm = std::clamp((db - kDbMin) / kDbRange, 0.0f, 1.0f);
      return static_cast<uint16_t>(std::lround(norm * 65535.0f));
  }
  ```
- **打包顺序（小端序上传为 `RG8`）**：
  - 将 `Uint8Array` 视图（即同一段 `ArrayBuffer`，偏移 32 字节）按 `gl.RG` / `gl.RG8` / `gl.UNSIGNED_BYTE` 直接上传纹理：
    - `texel.r` = 低 8 位 (`lo / 255.0`)
    - `texel.g` = 高 8 位 (`hi / 255.0`)
  - **Shader 解码还原**：
    ```glsl
    vec2 rg = texture(u_tileTex, uv).rg;
    // 小端序还原：val16 = hi * 256 + lo -> norm in [0, 1]
    float norm = (rg.g * 65280.0 + rg.r * 255.0) / 65535.0;
    float db = -160.0 + norm * 180.0;
    ```
  - **精度与开销**：分辨率高达 `0.00275 dB`，单张 `512 × 1025` 瓦片仅 **1.0 MB**，`512 × 513` 仅 **513 KB**，且不依赖任何非标准 WebGL 扩展。

> **注意**：`RG8` 拆字节纹理**禁止**开启硬件 `GL_LINEAR` 过滤（高低字节直接线性插值会在进位边界产生跳变毛刺）！纹理必须设为 `GL_NEAREST`，在 Fragment Shader 内手动对解码后的 `db` 值做 4 点双线性插值，或直接用 `R16F`（当运行时检测到 `OES_texture_float_linear` 可用时作为可选快速路径）。

---

## 3. 防乱序、任务取消与防抖策略

1. 每次修改 `SpectrogramConfig`，后端递增 `generationId` 并立即置位旧 `generationId` 的 `CancellationToken`。
2. 前端在缩放平移过程中使用 `AbortController` 管理在途 `fetch('tonemap://tile/...')`：若瓦片滑出当前视口（含左右 1 格预取缓冲区）或 `generationId` 已过期，立即中止请求。
3. 后端工作线程在每算完 16 列 FFT 时轮询一次 `token.is_cancelled()`，确保参数高频拖动时 CPU 零无效空转。

---

## 4. 播放游标高精度时钟同步

严禁后端以 60Hz 频率通过 IPC 轮询推送播放进度。改用音视频同步锚点机制：

```typescript
interface PlaybackClockAnchor {
  docId: string;
  playing: boolean;
  audioTimeSec: number;     // 锚点时刻对应的音频播放位置（秒）
  hostMonoMs: number;       // 锚点产生时的系统单调时钟（毫秒）
  playbackRate: number;     // 默认 1.0
}
```

- 后端仅在 `play / pause / seek / loop_wrap` 以及播放期间每 `500 ms` 推送一次校准锚点。
- 前端在 `requestAnimationFrame` 中根据本机单调时钟外推当前位置：
  `currentSec = anchor.audioTimeSec + ((nowMs - localAnchorMs) / 1000) * anchor.playbackRate`
- 当收到新校准锚点且误差 `< 15 ms` 时做平滑缓动收敛，避免播放指针抖动。
