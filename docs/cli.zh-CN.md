# Tonemap CLI 使用指南

[English](./cli.md) &nbsp;|&nbsp; **简体中文**

`tonemap` 是 Tonemap 的原生命令行工具（C++20 + FFmpeg + Vulkan Compute / AVX2+FMA・vDSP・PFFFT + libpng），与桌面端共享同一套 DSP 与母带分析内核，专为**批处理脚本、CI 质检、无头频谱出图以及 AI Agent 自动化音频分析**设计。

---

## 1. 安装与调用方式

| 分发渠道 | CLI 可执行文件 | PATH 配置 |
| :--- | :--- | :--- |
| **Microsoft Store** | `tonemap` | 安装后自动注册到用户 PATH，无需手动配置 |
| **Windows 绿色单文件版（GitHub Releases）** | `tonemap-<ver>-win64-cli.exe` | 零 DLL 依赖；可重命名为 `tonemap.exe` 并加入 PATH |
| **Linux x64 Tarball（GitHub Releases）** | `tonemap` | 解压后将目录加入 `PATH` 或软链至 `/usr/local/bin/tonemap` |

验证安装并查看自动探测的计算后端：

```bash
tonemap version
# 输出示例：Tonemap 1.3.1

tonemap version --pretty
```

```json
{
  "version": "1.3.1",
  "backend": {
    "kind": "vulkan_discrete",
    "device": "NVIDIA GeForce RTX 4080",
    "apiVersion": "1.3.289"
  }
}
```

> `backend.kind` 取值为 `vulkan_discrete`、`vulkan_integrated` 或 `cpu`（AVX2+FMA / vDSP / PFFFT 兜底）；软渲染器（如 `llvmpipe`）会被自动过滤。

---

## 2. 命令总览与约定

`tonemap` 采用**严格子命令**模式（不接受省略子命令的裸文件路径），基本语法为：

```text
tonemap <command> [options] <arguments>
```

| 子命令 | 用途 | 典型耗时 |
| :--- | :--- | :--- |
| `analyze` | 全曲母带体检：响度（LUFS / EBU R128 LRA）、8× 真峰值、分声道峰值与削波、动态范围、削波时间戳与声道标注、真假 Hi-Res/无损鉴定、8 频段谱均值/峰值、低频 Mid/Side 平衡 | ~50–500 ms / 曲 |
| `info` | 极速容器与音轨元数据探测（仅解析文件头，不解码音频） | `< 5 ms` / 曲 |
| `render` | 无头渲染高精度频谱图 PNG（`libpng` 压缩，支持 4 引擎 / 默认开启 2D 重分配 / 3 纵轴 / 9 色板 / 6 声道模式 / 局部时空裁剪） | ~0.3–1.5 s / 图 |
| `open` | 在 Windows 终端拉起桌面端 `tonemap-gui`（可附带音频文件路径） | 即时 |
| `skill` | 离线打印或导出内嵌的官方 Agent Skill（`SKILL.md`） | `< 1 ms` |
| `version` | 输出版本号；加 `--json` / `--pretty` 同步输出自动探测的计算后端（别名 `--version` / `-V`） | `< 1 ms` |
| `help` | 打印完整帮助信息（别名 `--help` / `-h`） | `< 1 ms` |

### 退出码规范

| 退出码 | 含义 |
| :---: | :--- |
| `0` | 全部任务执行成功（或无参运行 `tonemap` 打印帮助 / `version` / `help`） |
| `1` | 运行时失败（文件无法打开/解码、目录无音频文件、写出文件失败、批处理中存在失败项等） |
| `2` | 命令行参数错误（未知子命令、未知参数、缺少必填选项或参数值） |

错误项 JSON 约定：
- `info` / `analyze` 批处理中某个文件失败时，`results[]` 对应元素返回 `{ "ok": false, "path": "...", "error": "..." }` 且整批退出码为 `1`；
- `render --json` 失败时输出 `{ "ok": false, "error": "..." }` 且退出码为 `1`。

### 目录扫描支持的音频扩展名

当向 `info` 或 `analyze` 传入目录时，CLI 自动匹配以下 39 种音频格式（大小写不敏感）：

`.flac` `.wav` `.mp3` `.m4a` `.m4b` `.aac` `.adts` `.opus` `.ogg` `.oga` `.wv` `.ape` `.tak` `.tta` `.shn` `.mpc` `.dsf` `.dff` `.aiff` `.aif` `.aifc` `.caf` `.w64` `.rf64` `.au` `.snd` `.alac` `.ac3` `.eac3` `.dts` `.thd` `.mlp` `.mp2` `.m2a` `.wma` `.amr` `.oma` `.ra` `.mka`

---

## 3. 子命令详解

### 3.1 `tonemap info` — 极速元数据探测

仅打开容器与流头信息，不进行 PCM 全曲解码，适合快速清点大批量音频库。

```text
tonemap info <file|dir> [...] [options]
```

**选项：**

| 选项 | 说明 |
| :--- | :--- |
| `--json` | 输出紧凑单行 JSON |
| `--pretty` | 输出 2 空格缩进的格式化 JSON（隐含 `--json`） |
| `-o, --output <path>` | 将输出直接写入 UTF-8 文件（自动创建父目录，防止 stdout 截断） |
| `-r, --recursive` | 传入目录时递归扫描所有子目录 |

**示例：**

```bash
# 单文件人类可读输出
tonemap info track.flac

# 递归扫描整张专辑并导出 JSON 清单
tonemap info ./album -r --pretty -o inventory.json
```

**JSON 输出结构：**

```json
{
  "version": "1.3.1",
  "command": "info",
  "count": 1,
  "results": [
    {
      "ok": true,
      "elapsedMs": 2.49,
      "meta": {
        "path": "D:\\audio\\Studio_Master_96kHz.flac",
        "title": "Studio Master 96kHz",
        "artist": "Tonemap Audio Lab",
        "album": "Reference Suite",
        "codec": "flac",
        "sampleRate": 96000,
        "channels": 2,
        "bitDepth": 24,
        "bitrate": 3149000,
        "durationSec": 254.52,
        "streams": [
          {
            "index": 0,
            "codec": "flac",
            "sampleRate": 96000,
            "channels": 2,
            "bitDepth": 24,
            "bitrate": 3149000,
            "language": "",
            "title": ""
          }
        ]
      }
    }
  ]
}
```

---

### 3.2 `tonemap analyze` — 母带体检与无损鉴定

对每个文件执行单趟全曲解码与分析，输出 EBU R128 响度与响度范围（LRA）、8× 过采样 24 抽头 Kaiser 真实峰值、L/R 分声道峰值与削波明细、动态范围、带声道标注的削波事件时间戳、真假 Hi-Res/无损提示性结论、8 频段频谱统计及 `< 120 Hz` 立体声低频 M/S 平衡。

```text
tonemap analyze <file|dir> [...] [options]
```

**选项：** 除支持 `info` 全部通用选项（`--json`、`--pretty`、`-o/--output <path>`、`-r/--recursive`）外，还支持局部选区与带通计量选项：

| 选项 | 说明 |
| :--- | :--- |
| `--stream <index>` | 指定多音轨容器中的目标音轨索引（对应 `tonemap info` 输出的 `streams[].index`） |
| `--range <start>:<end>` | 额外计算指定起止秒数 A-B 选区指标（JSON 中附带含 `crestDb` 与 5 频段 `bandEnergyPct` 的 `selection` 对象） |
| `--bandpass <lo>:<hi>[:<slope>]` | 对 `--range`（或全曲）施加级联 Butterworth 带通滤波（斜率 `12` / `24` / `48` dB/oct，默认 `24`），在 `selection` 中输出 `bandLufs`、`bandTruePeakDbfs`、`bandRmsDbfs` 与 `bandPhaseCorrelation` |

**示例：**

```bash
# 单曲终端摘要
tonemap analyze master.wav

# 批量体检整个目录并写出结构化报告文件（推荐给脚本和 AI Agent）
tonemap analyze ./masters -r --pretty -o report.json
```

**JSON 输出结构（单条 `results[i]`）：**

```json
{
  "ok": true,
  "elapsedMs": 142.35,
  "meta": { "...": "与 info 相同" },
  "loudness": {
    "integratedLufs": -9.92,
    "loudnessRangeLu": 6.45,
    "maxShortTermLufs": -7.8,
    "truePeakDbtp": 0.05,
    "samplePeakDbfs": 0.0,
    "rmsDbfs": -12.41,
    "crestDb": 12.41,
    "drScore": 8.33,
    "isFloatPcm": false,
    "clippedSamples": 19,
    "nonfiniteSamples": 0,
    "clippedEvents": 17,
    "clippedTimesSec": [48.125, 62.41],
    "clippedChannels": ["L", "L+R"],
    "channels": [
      { "channel": "L", "truePeakDbtp": 0.05, "samplePeakDbfs": 0.0, "clippedSamples": 14 },
      { "channel": "R", "truePeakDbtp": -0.12, "samplePeakDbfs": -0.15, "clippedSamples": 5 }
    ]
  },
  "authenticity": {
    "verdict": "verified_hires",
    "isLosslessCodec": true,
    "reportedBitDepth": 24,
    "effectiveBitDepth": 24,
    "unusedLsbBits": 0,
    "bandwidthHz": 47300.0,
    "brickwallCutoffHz": 0.0,
    "brickwallDropDb": 0.0,
    "ultrasonicPeakDb": -61.73
  },
  "spectralBands": {
    "sub_20_60":           { "avgDb": -28.4, "peakDb": -11.2, "sideAvgDb": -44.1 },
    "bass_60_250":         { "avgDb": -24.1, "peakDb":  -8.9, "sideAvgDb": -35.0 },
    "low_mid_250_500":     { "avgDb": -26.7, "peakDb": -10.5, "sideAvgDb": -32.2 },
    "mid_500_2k":          { "avgDb": -25.9, "peakDb":  -9.8, "sideAvgDb": -30.1 },
    "upper_mid_2k_4k":     { "avgDb": -29.3, "peakDb": -12.1, "sideAvgDb": -33.4 },
    "presence_4k_6k":      { "avgDb": -31.8, "peakDb": -14.0, "sideAvgDb": -35.8 },
    "brilliance_6k_20k":   { "avgDb": -38.5, "peakDb": -17.3, "sideAvgDb": -41.2 },
    "ultrasonic_20k_plus": { "avgDb": -68.9, "peakDb": -61.7, "sideAvgDb": -71.5 }
  },
  "stereo": {
    "phaseCorrelation": 0.854,
    "minPhaseCorrelation": 0.218,
    "lowEndAvgDb": -26.2,
    "lowEndSideAvgDb": -40.5,
    "lowEndSideMinusMidDb": -14.3
  }
}
```

> **说明：**
> - `loudness.loudnessRangeLu` 严格遵循 **EBU Tech 3342**（广播样片误差 `±0.02 LU`、5 / 10 / 15 / 20 LU 参考向量误差 `0.00 LU`）。
> - `loudness.clippedTimesSec` 为 100 ms 聚并后的削波事件时刻（秒），单文件 JSON 中最多输出前 `32` 个时间点以防输出膨胀，总事件数见 `clippedEvents`；`loudness.clippedChannels` 为等长平行数组，标注每次削波所属声道（`"L"` / `"R"` / `"L+R"` / `"M"`）。
> - `loudness.channels` 提供分声道的 `truePeakDbtp`、`samplePeakDbfs` 与 `clippedSamples`（单声道为 `"M"`，立体声为 `"L"`/`"R"`，多声道为 `"ch1"`..`"chN"`）。
> - `spectralBands` 会自动跳过高于奈奎斯特频率的频段（例如 44.1 kHz 音频不会出现 `ultrasonic_20k_plus`）；单声道音频不含 `sideAvgDb` 与 `stereo` 字段。

**`authenticity.verdict` 枚举含义：**

| 枚举值 | 含义 |
| :--- | :--- |
| `verified_hires` | 可能是真 Hi-Res（无损封装、高采样率且 20 kHz 以上存在有效高频内容） |
| `verified_lossless` | 可能是真 CD 无损（`≥ 44.1 kHz` 无损封装、全带宽无明显有损砖墙截断） |
| `suspect_upsampled` | 疑似假 Hi-Res / 升频（高采样率封装，但高频在 CD/低频段处断崖截断） |
| `suspect_transcode` | 疑似有损转无损（FLAC/WAV 等无损容器，但检测到典型 MP3/AAC 砖墙切频） |
| `suspect_padded_bits` | 疑似伪 24-bit（声明 24-bit，但低位量化网格全零填充，有效位深实为 16-bit） |
| `lossy_native` | 原生有损格式（MP3 / AAC / Opus / Ogg 等） |
| `low_sample_rate` | 低采样率窄带音源（`< 44.1 kHz`，不适用无损鉴定） |
| `inconclusive` | 静音或信号过短，无法做出有效判定 |

---

### 3.3 `tonemap render` — 无头频谱图、波形与 2D 断面 PNG 渲染

调用核心原生引擎直接生成 `libpng` 压缩的 RGB24 频谱图、高精度时域波形图或 2D 频谱断面图，无需启动窗口（频谱模式存在原生 Vulkan 独显/核显时自动 GPU 加速——与 CPU 引擎实测 **像素 MAE = 0.00**——否则无缝回退 CPU，或用 `--backend auto|dgpu|igpu|cpu` 显式指定）。

```text
tonemap render <file> -o <out.png> [options]
```

**选项：**

| 选项 | 可选值 / 范围 | 默认值 | 说明 |
| :--- | :--- | :--- | :--- |
| `-o, --output <png>` | 文件路径 | **必填** | 输出 PNG 路径（自动创建父目录） |
| `--stream <index>` | 音轨索引整数 | 自动（默认音轨） | 指定多音轨容器中的目标音轨（对应 `tonemap info` 的 `streams[].index`） |
| `--mode <name>` | `reassigned` (`sswt`) \| `wavelet` \| `multires` \| `stft` \| `waveform` (`wave`) \| `slice` (`2d`, `rta`) | `reassigned` | 时频变换引擎、高精度时域波形或 2D 频谱断面渲染模式 |
| `--time <sec>` | `≥ 0`（别名 `--at`） | — | `--mode slice` 的单时间点瞬时 2D 断面（带 `φ` 全频段相位色带、瞬时电平与 Top 峰值；不传并配合 `--start`/`--end` 则输出 A-B 选区均谱断面） |
| `--tilt <dB/oct>` | `0` – `7.5` | `0` | 2D 断面斜率补偿（以 1 kHz 为支点，`> 0` 时自动叠画 `±3 dB` 参考目标走廊） |
| `--amp <val>` | `(0, 16]` 线性振幅上限 | 自动（`1.05` 或浮点余量） | 波形模式纵轴线性振幅上限（`--mode waveform`） |
| `--no-clip-markers` | 开关 | 关 | 波形模式下关闭红色/橙色削波及超 0 dBFS 高亮标记 |
| `--window-size <N>` | `128` – `32768` 的 2 的幂（别名 `--fft-size`） | 按采样率自动归一化（约 85 ms） | STFT / 三段多分辨率的名义窗长 |
| `--zero-pad <N>` | `1` \| `2` \| `4` \| `8` | `1` | STFT / 多分辨率零填充倍率（最高 262144 点 FFT，经紧凑 2048 行 Mel 瓦片投影） |
| `--window-fn <name>` | `hann` \| `hamming` \| `blackman_harris` (`bh`) \| `kaiser` \| `flattop` | `hann` | STFT / 多分辨率分析窗函数 |
| `--adaptive` | 开关 | 关 | 开启 Per-LOD 缩放自适应 STFT / 多分辨率窗长 |
| `--adaptive-bias <mode>` | `balanced` \| `transient` \| `frequency` | `balanced` | 自适应偏好（`transient` ÷2、`frequency` ×2，隐含 `--adaptive`） |
| `--reassigned-2d` | 开关（别名 `--2d`） | **开** | 开启对称 2D 时频重分配（Wavelet / STFT / 多分辨率均支持；v1.1.0 与 GUI 同步默认开启） |
| `--no-reassigned-2d` | 开关（别名 `--smooth`） | 关 | 关闭 2D 时频重分配（回退至 1D SSWT、平滑 Morlet 或经典 STFT/多分辨率） |
| `--bpo <N>` | `48` \| `72` \| `96`（别名 `--wavelet-bpo`） | `72` | Wavelet 音高网格密度（bins/八度） |
| `--wavelet-q <Q>` | `4` – `48` | `24` | Wavelet Q 值（GUI 预设：`12 / 16 / 24 / 32 / 48`） |
| `--vqt-gamma <Hz>` | `0` – `40` | `12` | 全频带双界 VQT 激进档位（`0` = 关闭/恒 Q、`6` = 温和、`12` = 均衡、`20` = 激进） |
| `--backend <name>` | `auto` \| `dgpu` \| `igpu` \| `cpu` | `auto` | 指定计算后端（`dgpu` = Vulkan 独显、`igpu` = Vulkan 核显 UMA、`cpu` = AVX2+FMA/PFFFT） |
| `--cpu` | 开关 | 关 | `--backend cpu` 的兼容别名 |
| `--scale <name>` | `mel` \| `linear` (`lin`) \| `log` | `mel` | 纵轴频率刻度 |
| `--palette <name>` | `inferno` \| `magma` \| `plasma` \| `rx_classic` (`rx`) \| `viridis` \| `turbo` \| `ice` \| `sox` \| `grayscale` (`gray`) | `inferno` | 色调映射色板 |
| `--channel <name>` | `mono` (`mono_mix`) \| `stereo_pan` (`pan`) \| `mid` \| `side` \| `left` (`l`) \| `right` (`r`) | `mono` | 声道/声像渲染模式（`stereo_pan` 采用左青/中金/右品红着色） |
| `--width <px>` | `128` – `4096` | `1280` | 输出图像宽度（像素） |
| `--height <px>` | `64` – `2160` | `600` | 输出图像高度（像素） |
| `--floor <dB>` | 数值（dBFS） | `-110` | 动态范围下限 |
| `--ceiling <dB>` | 数值（dBFS） | `0` | 动态范围上限 |
| `--gamma <val>` | 正数 | `1.0` | 对比度 Gamma |
| `--start <sec>` | `≥ 0` | `0` | 渲染起始时间（秒） |
| `--end <sec>` | `> start` | 全曲结尾 | 渲染结束时间（秒） |
| `--fmin <Hz>` | `≥ 0`（`log` 模式下 `≥ 20`） | `0`（`log` 为 `20`） | 纵轴最低频率（Hz） |
| `--fmax <Hz>` | `> fmin` | 奈奎斯特频率 | 纵轴最高频率（Hz） |
| `--json` | 开关 | 关 | 在 stdout 输出本次渲染的 JSON 元信息回执 |
| `--pretty` | 开关 | 关 | 格式化 JSON 回执（隐含 `--json`） |

**常用示例：**

```bash
# 1. 默认高清出图（2D 重分配 VQT 小波，72 BPO，Q=24，γ=12 Hz + Mel 刻度 + Inferno 色板 + 1280x600）
tonemap render song.flac -o spec.png

# 2. 排查假 Hi-Res 砖墙切频（平滑线性 STFT + 聚焦 14kHz~48kHz）
tonemap render suspect.flac -o hf_check.png --mode stft --no-reassigned-2d --scale linear --fmin 14000 --fmax 48000

# 3. 声场定位审查（立体声声像着色 + 超密 96 BPO 小波 + 30s~60s 副歌片段）
tonemap render mix.wav -o chorus_pan.png --channel stereo_pan --bpo 96 --wavelet-q 32 --start 30 --end 60 --width 1920 --height 800 --json

# 4. 逐采样点放大查看平顶削波瞬态（4× Lanczos-3 曲线 + 红色削波采样点）
tonemap render hot_master.flac -o clip_zoom.png --mode waveform --start 48.120 --end 48.130 --width 1280 --height 480 --json

# 5. 导出 45.2s 瞬时 2D 频谱断面（+4.5 dB/oct 母带斜率补偿、±3 dB 目标走廊、φ 相位色带与 JSON 峰值表）
tonemap render master.flac -o slice_45s.png --mode slice --time 45.2 --tilt 4.5 --json
```

**`--json` 回执示例：**

```json
{
  "ok": true,
  "version": "1.3.1",
  "command": "render",
  "input": "D:\\audio\\Studio_Master_96kHz.flac",
  "output": "spec.png",
  "width": 1280,
  "height": 600,
  "lod": 0,
  "windowSize": 0,
  "reassigned2d": true,
  "backend": {
    "kind": "vulkan_discrete",
    "device": "NVIDIA GeForce RTX 4080",
    "apiVersion": "1.3.289"
  },
  "tilesRendered": 3,
  "startSec": 0.0,
  "endSec": 254.52,
  "fminHz": 0.0,
  "fmaxHz": 48000.0,
  "bytes": 1111246,
  "elapsedMs": 118.42
}
```

---

### 3.4 `tonemap open` — 拉起桌面 GUI

**仅支持 Windows**（在 Linux / macOS 上调用会提示桌面宿主尚未就绪并返回退出码 `1`）。在 Windows 上优先启动同目录下的 `tonemap-gui.exe`，找不到时回退到系统 PATH；传入文件参数时将自动打开首个音频文件：

```powershell
# 打开空窗口
tonemap open

# 打开并直接加载指定音频文件
tonemap open .\master.flac
```

---

### 3.5 `tonemap skill` — 打印或导出内置 Agent Skill

直接输出二进制内嵌的官方 [`SKILL.md`](../skills/tonemap/SKILL.md) 文本（不依赖外部目录、跨平台离线可用），方便任意 AI Agent 即时读取或导出到各自环境的 Skills 目录：

```bash
# 直接打印到 stdout（AI Agent 可直接读取）
tonemap skill

# 导出到指定 Agent 的 Skills 目录（自动创建父目录）
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md
```

---

### 3.6 `tonemap version` — 版本与计算后端探测

输出当前 Tonemap 版本号；配合 `--json` / `--pretty` 同步报告自动探测的计算后端类型（`vulkan_discrete` / `vulkan_integrated` / `cpu`）、硬件设备名与 Vulkan API 版本：

```bash
tonemap version
tonemap version --json
tonemap version --pretty
```

---

## 4. 批处理与 AI Agent 集成建议

### 获取官方 Agent Skill（可选）

官方提供符合开放 Agent Skills 规范的 [`skills/tonemap/SKILL.md`](../skills/tonemap/SKILL.md)（同时已直接内嵌在 `tonemap` CLI 中），可供主流 AI 编程助手（Antigravity、Claude Code、Codex、Cursor、Gemini CLI 等）按需获取：

```bash
# 方式 1：直接通过已安装的 CLI 打印或导出到你所用 Agent 的 Skills 目录（离线可用）
tonemap skill
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md

# 方式 2：通过 Open Agent Skills CLI 从仓库安装
npx skills add kingsznhone/tonemap
```

### 避免大批量 stdout 截断

批量分析数十/上百首曲目时，命令行管道或 Agent 工具对 stdout 往往有字符上限。**强烈建议始终加 `-o <file.json>`** 将完整结果直接落盘为 UTF-8 文件，再由脚本或 Agent 读取解析：

```powershell
tonemap analyze "D:\AudioLibrary" -r --json -o ".\audit.json"
```

### AI Agent“数值 + 视觉”双模态审计范例

让多模态 AI Agent 像专业母带工程师一样审曲，只需两步：

1. **量化体检**：调用 `tonemap analyze <file> --pretty -o analysis.json`，读取 LUFS、LRA、L/R 分声道真峰值与削波（`channels[]` / `clippedChannels[]`）、削波时间戳、无损鉴定结论及 8 频段能量分布；
2. **视觉复核**：若发现可疑切频（如 `suspect_transcode` / `suspect_upsampled`）或削波点（`clippedTimesSec[0]`），针对性调用 `tonemap render` 导出局部高分辨率 PNG，交给多模态模型看图确认：

```bash
# 例：放大首个削波点附近 ±2 秒的线性高频图
tonemap render mix.wav -o clip_inspect.png --mode reassigned --scale linear --start 10.3 --end 14.3 --width 1280 --height 600 --json
```

### Python 快速筛选示例

```python
import json, subprocess

subprocess.run(
    ["tonemap", "analyze", "./album", "-r", "--json", "-o", "report.json"],
    check=True,
)
report = json.load(open("report.json", encoding="utf-8"))
for item in report["results"]:
    if not item["ok"]:
        continue
    verdict = item["authenticity"]["verdict"]
    tp = item["loudness"]["truePeakDbtp"]
    if verdict.startswith("suspect_") or tp > -1.0:
        print(f"[WARN] {item['meta']['path']} | verdict={verdict} | TP={tp} dBTP")
```
