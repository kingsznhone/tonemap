# Tonemap

**Tonemap** 是一款受 [Spek](https://github.com/alexkay/spek) 启发、面向现代桌面平台重写的高性能交互式音频频谱分析仪。

它以 **C++20 + FFmpeg** 作为原生计算与音频引擎，搭配 **系统原生 WebView + WebGL2** 渲染前端，在保持原生应用极速轻量的同时，提供地图级无限缩放、实时 GPU 色调映射（Tone Mapping）、高密度自适应重算与多维音频体检能力。

> 项目当前处于原型架构阶段（MVP Prototype），详细设计与工程规范见 [`docs/`](./docs/)。

---

## 核心特性规划

- **丝滑的交互式探索**：二维无级缩放与平移（时间轴 / 频率轴独立控制）、框选放大、缩略图导航条（Minimap）。
- **GPU 实时色调映射（0 重算延迟）**：后端输出高精度 16-bit 原始 dB 瓦片，前端 WebGL2 着色器实时调节 `Floor / Ceiling / Gamma` 与色板（Inferno / Magma / Viridis / Plasma / iZotope RX / SoX / 色盲友好），120fps 无卡顿。
- **自适应高密度 FFT 瓦片金字塔（LOD）**：全曲秒开概览；局部放大时自动提高时间重叠率（Overlap 最高至 93.75%）按需重算当前视口，支持多分辨率 STFT、零填充（Zero-Padding）与线性 / 对数 / Mel 频率轴。
- **全格式覆盖与听觉联动**：基于 FFmpeg 静态/动态嵌入，通吃 FLAC / WAV / MP3 / AAC / Opus / APE / TAK / WavPack / DSD 及常见视频音轨；集成 `miniaudio` 支持点哪播哪、框选 A-B 循环与频段带通独听。
- **专业分析工具**：实时十字准星（时间 / 频率 / 音高音分 / dBFS）、实时 2D 断面频谱与峰值包络线、Mid-Side / 声道对比、双文件 A/B 差值频谱（Diff Mode）、LUFS / True Peak / DR / 削波检测。
- **轻量跨平台**：原生支持 **Windows (WebView2)**、**macOS (WKWebView)** 与 **Ubuntu / Linux (WebKitGTK)**，双语言栈（C++20 + TypeScript），零 Electron 体积包袱。

---

## 架构概览

```text
┌────────────────────────────────────────────────────────┐
│  web/ — UI & WebGL2 渲染层（TypeScript + Vite）         │
│  无限缩放地图画布 · 1D LUT 色板 · 十字准星 · 断面图      │
└───────────────────▲───────────────────────┬────────────┘
  tonemap://tile/*  │ (Uint16/RG8 二进制瓦片) │ RPC (JSON)
┌───────────────────┴───────────────────────▼────────────┐
│  host/ — 原生跨平台宿主薄壳（C++20 + 原生 WebView）      │
│  Win (WebView2) │ macOS (WKWebView) │ Linux (WebKitGTK)│
└───────────────────▲───────────────────────┬────────────┘
                    │ C++ 进程内直接调用      │
┌───────────────────┴───────────────────────▼────────────┐
│  core/ — 纯标准 C++20 音频与 DSP 引擎（零平台差异）      │
│  FFmpeg 解码 · FFTW3/PocketFFT 瓦片引擎 · miniaudio 播放 │
└────────────────────────────────────────────────────────┘
```

---

## 文档索引

所有架构决策、通信协议、算法参数与编码规范均维护在 `docs/` 目录中：

| 文档 | 内容说明 |
| :--- | :--- |
| [docs/architecture.md](./docs/architecture.md) | 整体三层架构、模块边界、线程模型、内存/显存 LRU 生命周期 |
| [docs/protocol.md](./docs/protocol.md) | 控制面 JSON-RPC 与数据面 `tonemap://` 二进制瓦片协议、取消机制与播放同步 |
| [docs/dsp-and-rendering.md](./docs/dsp-and-rendering.md) | STFT / LOD 瓦片金字塔算法规范、窗函数与 WebGL2 Tone Mapping 着色器设计 |
| [docs/coding-standards.md](./docs/coding-standards.md) | C++20 / TypeScript 代码规范、三端跨平台红线与版本路线图（Roadmap） |

---

## 目录结构

```text
tonemap/
├── CMakeLists.txt          # 顶层 CMake 构建入口
├── vcpkg.json              # C++ 第三方依赖清单（FFmpeg / FFTW3 / nlohmann-json 等）
├── LICENSE                 # GNU General Public License v3.0
├── README.md
├── docs/                   # 架构设计与技术规范文档
├── core/                   # 纯 C++20 计算核心（解码、FFT 瓦片金字塔、播放、体检）
│   ├── include/tonemap/    # 公共头文件（稳定接口层）
│   └── src/                # 实现源码
├── host/                   # 跨平台原生窗口与 WebView 宿主薄壳
│   └── src/
└── web/                    # 前端 UI 与 WebGL2 频谱渲染器（Vite + TypeScript）
    ├── src/
    │   ├── renderer/       # WebGL2 着色器、1D LUT 色板、瓦片图集管理
    │   ├── bridge/         # 与 C++ Host 的 RPC 与二进制瓦片客户端
    │   └── ui/             # 交互面板、十字准星、坐标轴与主题
    └── package.json
```

---

## 快速开始（开发环境）

### 前置要求

- **C++ 工具链**：支持 C++20 的编译器（Windows MSVC 2022+ / macOS Clang / Ubuntu GCC 11+）、`CMake >= 3.24`、`vcpkg`
- **前端工具链**：`Node.js >= 20`、`pnpm`
- **平台 WebView 运行时**：
  - Windows：Edge WebView2 Runtime（Win10/11 默认预装）
  - macOS：系统自带 WebKit / WKWebView
  - Ubuntu：`sudo apt install libwebkit2gtk-4.1-dev libgtk-3-dev`

### 构建步骤（原型骨架）

```bash
# 1. 安装前端依赖并启动热更新开发服务
cd web
pnpm install
pnpm dev

# 2. 配置并构建 C++ 核心与宿主（需设置 VCPKG_ROOT 环境变量）
cd ..
cmake -B build -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release
```

---

## 开源协议

本项目基于 **GNU General Public License v3.0 (GPL-3.0)** 开源，详见 [LICENSE](./LICENSE)。

选用 GPL v3 使本项目能够合法、无障碍地与 **FFmpeg (GPL 构建)** 及 **FFTW3** 等顶级自由开源音频/信号处理库深度集成。
