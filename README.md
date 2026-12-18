# Tonemap

**Tonemap** 是一款面向现代桌面平台重写的**高性能 GPU 音频频谱与母带分析工具**。

它以 **C++20 + FFmpeg + FFTW3 + miniaudio** 作为原生计算与播放引擎，搭配 **系统原生 WebView + WebGL2 + Svelte 5 + Tailwind CSS v4** 渲染前端，提供地图级无级缩放、0 ms GPU 色调映射、同步压缩小波超分辨、声像着色与相位示波器、真假 Hi-Res/无损提示性鉴定以及 20 MB 单文件绿色便携版。

---

## 核心特性

- **四大时频变换引擎（`Ctrl+1..4`）**：
  - **同步压缩小波重分配（SSWT，默认）**：基于复 Morlet 小波沿瞬时频率脊线重分配，呈现 1 像素级锐利谐波细丝，彻底消除传统重分配黑斑；
  - **恒 Q 复 Morlet 小波（Wavelet）**：八度等比对数分辨率，兼顾低频音高与高频瞬态；
  - **经典 STFT**（512–16384 窗长，1×/2×/4× 零填充，5 种窗函数）与 **自适应 4 频段多分辨率 STFT**。
- **WebGL2 GPU 实时色调映射（0 重算延迟）**：
  - 后端输出 16-bit 原始 dBFS 瓦片（`TMT1`）及立体声声像瓦片（`TMT2`），前端 60–240 fps 实时调节 `Floor`（默认 `-110 dBFS`）/`Ceiling`/`Gamma` 与 6 套科学色板，所见即所得导出高清 PNG。
  - 支持 **Mel（默认）/ 线性 / 对数** 三种频率刻度（`1 / 2 / 3`）、钢琴音高网格与 **谐波泛音游标**（`H` 键显示 `½f, 2f–8f`）。
- **声场、相位与母带分析**：
  - **立体声声像着色（Stereo Pan）**：左青蓝 / 中金黄 / 右品红直视立体声场；
  - **实时李萨如相位示波器（Lissajous Vectorscope）** + 相位相关性计量条（`-1 .. +1`）；
  - **一键声道矩阵**：`混音 / 声像 / Mid / Side / L / R` 单点切换；
  - **2D 实时频谱断面图**：含峰值/均值/Side（`L−R`）包络、**Tilt 斜率补偿**（`0 / +3 / +4.5 dB/oct @ 1 kHz`）与 **跨曲冻结对比快照（Freeze）**。
- **全曲综合导览轨 & 音频体检**：
  - 48 px 合一导览轨融合 **频谱缩略图 + Peak/RMS 波形 + EBU R128 短期 LUFS（3s 滑窗）+ `-14 LUFS` 参考线 + 削波红钉**，支持滚轮缩放、拖拽视口与点击削波钉一键飞跃放大（`±0.45 s`）；
  - **后台单趟全曲体检**：积分响度（LUFS）、4× 过采样真实峰值（True Peak）、动态范围（TT-DR）、削波采样定位，以及 **Hi-Res / 无损提示性鉴定**（有效位深量化网格检测、实测带宽、砖墙切频与 24–42 kHz 超声峰值）。
- **听觉联动 & 精密测量**：
  - 基于 `miniaudio` 点哪播哪、`Alt+Drag` 框选 A-B 循环与实时四阶巴特沃斯（24 dB/oct）带通独听；
  - `Shift+Drag` / `Alt+Drag` 框选自动切换为 **测量尺 HUD**（实时换算 `Δt / Hz / BPM` 与 `Δf / 半音 / 八度`）。
- **8 语种本地化 & 现代分发**：
  - 内置 **简体中文 / 繁體中文 / English / 日本語 / 한국어 / Deutsch / Français / Español**，启动自动匹配系统语言（不支持时回退英语）；
  - Windows 提供 **约 20 MB 零外部依赖独立便携版（GUI + CLI 各单文件）** 与 **Microsoft Store MSIX 安装包**（自动注册 `tonemap` CLI 与 `tonemap-gui` 到用户 PATH）。
- **命令行工具（`tonemap` CLI，AI Agent 友好）**：
  - 严格子命令设计：`tonemap analyze`（响度/削波/无损鉴定/8 频段能量/低频 M/S 平衡）、`tonemap info`（< 5 ms 极速元数据探测）、`tonemap render`（基于 `libpng` 无头频谱图 PNG 渲染）、`tonemap open`（Windows 下拉起 `tonemap-gui`）、`tonemap skill`（打印或导出内置官方 Agent `SKILL.md`）；
  - 原生支持 `--json` / `--pretty` 与 `-o/--output <path>` 直写文件，避免管道缓冲区截断。

---

## 架构概览

```text
┌─────────────────────────────────────────────────────────────┐
│  web/ — Svelte 5 + Tailwind v4 + 纯 TS WebGL2 渲染内核        │
│  WebGL2 瓦片着色器 · 导览轨 · 2D 断面 · 相位示波器 · 8 语种   │
└────────────────────▲───────────────────────┬────────────────┘
  tonemap://tile/*   │ (TMT1/TMT2/TMS1 二进制)│ JSON-RPC
┌────────────────────┴───────────────────────▼────────────────┐
│  host/ — 原生桌面 WebView 宿主薄壳（C++20 + 内嵌前端资源）     │
│  Windows WebView2（已实现） · macOS / Linux（规划中）         │
└────────────────────▲───────────────────────┬────────────────┘
                     │ C++ 进程内直接调用     │
┌────────────────────┴───────────────────────▼────────────────┐
│  core/ — 纯标准 C++20 音频与 DSP 静态库（零平台差异）          │
│  FFmpeg 解码 · FFTW3 四引擎瓦片金字塔 · miniaudio · 音频体检  │
└─────────────────────────────────────────────────────────────┘
```

---

## 文档索引

| 文档 | 内容说明 |
| :--- | :--- |
| [docs/cli.md](./docs/cli.md) | `tonemap` CLI 使用指南（`analyze` / `info` / `render` / `open`、JSON Schema、退出码与 AI Agent 集成） |
| [docs/architecture.md](./docs/architecture.md) | 三层架构、线程模型、LRU 缓存、统一版本控制与打包分发 |
| [docs/protocol.md](./docs/protocol.md) | 控制面 JSON-RPC、`tonemap://` 瓦片（`TMT1`/`TMT2`）与示波器（`TMS1`）二进制协议 |
| [docs/dsp-and-rendering.md](./docs/dsp-and-rendering.md) | 四大时频变换（SSWT / Morlet / Multi-Res / STFT）、LOD 迟滞策略、WebGL2 渲染与无损鉴定算法 |
| [docs/coding-standards.md](./docs/coding-standards.md) | C++20 / TypeScript 规范、跨平台红线、测试基线与开发路线图 |

---

## 目录结构

```text
tonemap/
├── VERSION                    # 统一版本号唯一事实源（可由环境变量 TONEMAP_VERSION 覆盖）
├── CMakeLists.txt             # 顶层 CMake 构建入口（解析 VERSION / TONEMAP_VERSION）
├── CMakePresets.json          # Ninja + vcpkg 构建预设（debug / release，全静态链接）
├── vcpkg.json                 # C++ 第三方依赖清单（FFmpeg / FFTW3 / libpng / miniaudio / nlohmann-json / Catch2 / WebView2 / WIL）
├── cmake/ci-triplets/         # CI Release-only vcpkg triplet 覆盖配置
├── LICENSE                    # GNU General Public License v3.0 (GPLv3)
├── .github/workflows/         # test.yml 与 release.yml 拆分的手动 / Release 三平台矩阵
├── core/                      # 纯 C++20 引擎库、tonemap CLI 与 Catch2 单元测试
├── host/                      # 原生桌面宿主（Win32 WebView2 + 内嵌前端资源 + .rc 版本信息）
├── packaging/msix/            # MSIX 清单模板与多 DPI 商店资产生成器
├── scripts/
│   ├── package-windows.ps1    # Windows 便携单文件（GUI + CLI）与 MSIX 一键打包脚本
│   └── install-dev-msix.ps1   # 本地开发者模式一键注册覆盖开发版 MSIX 脚本
├── skills/tonemap/SKILL.md    # 供外部 AI Agent 可选安装的标准 Skill
├── docs/                      # 架构、协议、DSP、CLI 与规范文档
└── web/                       # Svelte 5 + Tailwind v4 + TypeScript WebGL2 前端
    └── src/
        ├── bridge/            # RPC 客户端与二进制协议解析
        ├── i18n/              # 8 语种模块化字典与系统语言检测
        ├── renderer/          # 纯 TS WebGL2 / 2D 覆盖层 / 断面 / 导览轨渲染内核
        └── ui/                # Svelte 5 组件（工具栏、检查器、示波器、关于弹窗等）
```

---

## 构建、版本控制与打包

### 统一版本号机制

全仓库（C++ `tonemap` CLI / Windows `.exe` 文件属性 / MSIX 清单 / 前端关于弹窗 / 打包文件名）共用单一版本源，解析优先级如下：

1. **环境变量 `TONEMAP_VERSION`**（最高优先级，自动去除可选前导 `v`，如 `TONEMAP_VERSION=v0.2.0` → `0.2.0`）；
2. **仓库根目录 [`VERSION`](./VERSION)** 文件（本地开发默认读取）。

在 GitHub Actions 中工作流分为两套（共享同一套 Release-only vcpkg 二进制缓存，所有 Artifact 均保留 1 天）：
- [`test.yml`](./.github/workflows/test.yml)（手动 `workflow_dispatch`）：三平台测试矩阵（`web` 前端类型检查构建 + Windows/macOS/Linux `Catch2` 单元测试与 CLI 冒烟）；
- [`release.yml`](./.github/workflows/release.yml)（`release: [published]` 或手动 `workflow_dispatch`）：从 Tag/输入/`VERSION` 解析 SemVer，全平台构建并上传公开产物（Windows 传入 `-SkipMsix` 仅打包双便携单文件 EXE + macOS/Linux Tarball）至 GitHub Release；微软商店 `.msix` 仅在本地通过 `scripts/package-windows.ps1`（自动读取未跟踪的 `packaging/msix/msstore.local.json`）生成并直接上传商店。

### 本地开发与打包（Windows）

```powershell
# 1. 构建前端
cd web
npm ci
npm run build

# 2. 构建发布版并运行 Catch2 单元测试（需先通过 vcpkg 安装 x64-windows-static 到 vcpkg_installed）
# vcpkg install --triplet x64-windows-static --overlay-triplets=cmake/ci-triplets --x-install-root=vcpkg_installed
cd ..
cmake --preset release
cmake --build --preset release --parallel
ctest --test-dir build/release --output-on-failure

# 3. 打包单文件便携版（GUI + CLI）与 MSIX（可临时用 $env:TONEMAP_VERSION 覆盖版本号）
$env:TONEMAP_VERSION = "1.0.0"
.\scripts\package-windows.ps1

# 4. 本地开发者模式一键注册/覆盖安装开发版 MSIX（自动注册 tonemap 与 tonemap-gui 到 PATH）
.\scripts\install-dev-msix.ps1
```

### 命令行用法（`tonemap` CLI）

```powershell
# 查看版本与帮助
tonemap version
tonemap help

# 极速元数据探测（< 5 ms）
tonemap info track.flac --json

# 批量母带体检 + 无损鉴定，直接写出 JSON 文件
tonemap analyze .\album_dir -r --pretty -o report.json

# 无头渲染高清频谱图 PNG（libpng 压缩）
tonemap render track.flac -o spec.png --mode reassigned --scale mel --palette inferno --width 1280 --height 600 --json

# 从命令行拉起桌面 GUI（tonemap-gui）
tonemap open track.flac
```

---

## 开源协议

本项目基于 **GNU General Public License v3.0 (GPLv3)** 开源，详见 [LICENSE](./LICENSE)。
选用 GPLv3 便于与 **FFmpeg** 及 **FFTW3** 等顶级自由开源音频与信号处理库深度静态集成。
