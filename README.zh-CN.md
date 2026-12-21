<div align="center">
  <img src="./web/src/assets/tonemap-icon.png" alt="Tonemap" width="112" height="112" />
  <h1>Tonemap</h1>
  <p>
    <strong>新一代高性能 GPU 音频频谱、母带分析与 AI 声学命令行工具</strong>
  </p>

  <p>
    <a href="./README.md">English</a> &nbsp;|&nbsp; <strong>简体中文</strong>
  </p>

  <p>
    <a href="https://github.com/kingsznhone/tonemap/releases"><img src="https://img.shields.io/badge/version-v1.1.0-f59e0b?style=flat-square" alt="Version v1.1.0" /></a>
    <a href="./LICENSE"><img src="https://img.shields.io/badge/license-GPLv3-10b981?style=flat-square" alt="License GPLv3" /></a>
    <img src="https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-0284c7?style=flat-square&logo=windows&logoColor=white" alt="Windows 10/11" />
    <img src="https://img.shields.io/badge/Linux-x64%20CLI-475569?style=flat-square&logo=linux&logoColor=white" alt="Linux x64 CLI" />
    <img src="https://img.shields.io/badge/i18n-8%20Languages-8b5cf6?style=flat-square" alt="8 Languages" />
    <img src="https://img.shields.io/badge/privacy-100%25%20Offline-0f172a?style=flat-square" alt="100% Offline" />
  </p>

  <p>
    <a href="https://apps.microsoft.com/detail/9NBNGCPGL5B7">
      <img src="https://get.microsoft.com/images/zh-cn%20dark.svg" alt="从 Microsoft 获取" width="200" />
    </a>
  </p>
</div>

> [!TIP]
> **开源免费 · 欢迎支持持续开发**
> Tonemap 基于 **GPLv3** 协议永久开源免费，你可以随时在 [GitHub Releases](https://github.com/kingsznhone/tonemap/releases) 免费下载完整功能的 ~23 MB 单文件绿色便携版。
> 如果 Tonemap 帮到了你的工作或发烧体验，欢迎力所能及地在 [**Microsoft Store**](https://apps.microsoft.com/detail/9NBNGCPGL5B7) 购买一份支持项目持续迭代——同时享有**商店自动更新**与**开箱即用的 `tonemap` 全局命令行集成**。

---

<div align="center">
  <img src="./docs/images/overview.webp" alt="Tonemap 主界面：SSWT 超分辨频谱、全曲响度导览轨、削波红钉与 Hi-Res 体检" width="100%" />
  <p><sub>WebGL2 240 fps 实时频谱全景 · 同步压缩小波（SSWT）· 合一响度导览轨与 17 处削波红钉 · Hi-Res 真无损体检</sub></p>
</div>

<table>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/hires-harmonics.webp" alt="真假 Hi-Res 与无损鉴伪及谐波泛音游标" width="100%" /><br />
      <sub><strong>真假 Hi-Res / 无损鉴伪 &amp; 谐波游标（H）</strong><br />一眼识破 24.7 kHz 升频断崖切频，实时叠加 ½f–8f 泛音列与音高读数</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/stereo-pan.webp" alt="立体声声像着色与李萨如相位示波器" width="100%" /><br />
      <sub><strong>立体声声像着色 &amp; 李萨如相位示波器</strong><br />左青 / 中金 / 右品红透视声场能量分布，联动实时相位相关度与 2D 断面</sub>
    </td>
  </tr>
</table>

---

## 核心亮点

- **自动探测 Vulkan Compute GPU 计算核心（零外部依赖 + CPU 无缝兜底）**
  - 运行期通过 `volk` 动态探测硬件 GPU（**原生独显 → 原生核显 → CPU FFTW3 兜底**，严格剔除软渲染与 D3D12 转译层），无静态 `vulkan-1.dll` 依赖，任何电脑开箱即用；
  - 基于 `VkFFT` 与 8 个内嵌 GLSL 450 计算着色器，2D 时频重分配、三段多分辨率 STFT 与变 Q 小波端到端提速 **10×–28×**，底部状态栏实时显示当前加速硬件徽标（`VK · <GPU>` / `CPU`）。
- **高精度 Wavelet / STFT 双系列时频分析引擎（按 `T` 一键切换）**
  - **2D 时频重分配变 Q 小波（VQT + 2D 重分配，默认开启）**：融合 ERB 变 Q Morlet 滤波（默认 `γ = 12 Hz` 锐化 100 Hz 以下底鼓瞬态）、`~0.24 ms` 近景 LOD 8–9 与 `±45 ms` 物理时间 Halo，将谐波与鼓点冲击同时聚焦至 1 px 级锐度（支持一键切换 1D SSWT 与平滑小波）；
  - 同时内置 **三段相对窗长多分辨率 STFT**（`<750 Hz: 2×`、`750 Hz–3 kHz: 1×`、`>3 kHz: ½×`）与 **经典 STFT**：默认开启 **Per-LOD 缩放自适应窗长** 与 **Auger–Flandrin 2D 时频重分配**，按采样率自动归一化，支持 `128–32768` 窗长、最高 **`8×` 零填充（262144 点 FFT）** 紧凑 2048 行 Mel 瓦片与 5 种窗函数。
- **WebGL2 GPU 实时色调映射 & 超长多小时录播原生支持**
  - 60–240 fps 地图级无级缩放，配备 **1 GB 内存 + 1 GB 显存** 双级瓦片 LRU 缓存与跨瓦片水平无缝拼接；拖动 `Floor` / `Ceiling` / `Gamma` 或切换 6 套科学色板零重算延迟，所见即所得导出高清 PNG；
  - 专为 **3–24 小时超长音频** 优化：28 级 LOD 金字塔、独立持久化随机 Seek 解码器与粗 LOD 稀疏直算快路径（单块内存 `< 0.5 MB`），配套响应式 `H:MM:SS` 防重叠时间轴；
  - 一键切换 **Mel / 线性 / 对数** 频率刻度（`1 / 2 / 3`），支持钢琴音高网格与 **谐波泛音游标**（按 `H` 键实时显示 `½f` 与 `2f–8f`）。
- **母带级声场、相位与 2D 频谱断面**
  - **立体声声像着色（Stereo Pan）**、**实时李萨如相位示波器** + 相关性计量，支持 `混音 / 声像 / Mid / Side / L / R` 一键切换；
  - **2D 实时频谱断面图** 支持峰值/均值/Side 包络、Tilt 斜率补偿（`0 / +3 / +4.5 dB/oct`）及 **跨曲冻结快照对比（Freeze）**。
- **全曲合一导览轨 & 真假无损体检**
  - 顶部 48 px 导览轨集 **频谱缩略图 + Peak/RMS 波形 + EBU R128 短期 LUFS + `-14 LUFS` 参考线 + 削波红钉** 于一体，滚轮流畅缩放，点击红钉一键飞跃放大定位失真瞬间；
  - 后台单趟输出 **积分响度（LUFS）**、**4× 真实峰值（dBTP）**、**动态范围（TT-DR）** 及 **Hi-Res / 无损提示性鉴定**（有效位深、实测带宽、砖墙切频与超声峰值）。
- **听觉联动与精密测量**
  - 点击即播、`Alt+Drag` 框选 **A-B 循环与实时 24 dB/oct 带通频段独听**，想听哪段频率就只听哪段；
  - 框选同时呼出精密测量尺 HUD，实时换算时间差、频率、BPM 与音程（半音 / 八度）。
- **8 种语言 · 全格式 · 100% 本地离线**
  - 内置 **简体中文 / 繁體中文 / English / 日本語 / 한국어 / Deutsch / Français / Español**，启动自动跟随系统语言；
  - 原生支持 FLAC、WAV、ALAC、APE、MP3、AAC、Opus、OGG、WV 等几乎全部主流音频格式，零数据上传。

---

## 为 AI Agent 而生的命令行声学专武（`tonemap` CLI）

除了桌面 GUI，Tonemap 还内置与核心 DSP 引擎同源的 `tonemap` 命令行工具，让多模态 AI 助手、自动化质检流水线与批量脚本真正“听懂并看懂”本地音频：

```bash
# 极速探测音频元数据（< 5 ms）
tonemap info track.flac --json

# 全曲母带体检 + 无损鉴伪 + 8 频段能量 + 低频 M/S 平衡，直接输出 JSON 文件
tonemap analyze ./album -r --pretty -o report.json

# 无头渲染高分辨率频谱 PNG，直接交给视觉大模型审图诊断
tonemap render track.flac -o spec.png --mode reassigned --scale mel --palette inferno

# 离线打印或导出官方 Agent Skill（SKILL.md），零门槛接入任意 AI 助手
tonemap skill
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md
```

完整子命令参数与 JSON Schema 见 [**CLI 使用指南**](./docs/cli.zh-CN.md)。

---

## 获取与安装

| 渠道 | 包含内容 | 特点 |
| :--- | :--- | :--- |
| [**Microsoft Store**](https://apps.microsoft.com/detail/9NBNGCPGL5B7)（推荐） | Windows 桌面 GUI + `tonemap` CLI | **付费支持持续开发**、商店自动更新、安装即自动注册 `tonemap` 与 `tonemap-gui` 到系统 PATH |
| [**GitHub Releases**](https://github.com/kingsznhone/tonemap/releases) | Windows 单文件绿色版（GUI / CLI）· Linux x64 CLI 压缩包 | **完全免费**、单文件约 23 MB、零外部 DLL 依赖，解压即用 |

---

## 技术文档与开发者入口

如果你对 Tonemap 的底层实现、构建打包或二次开发感兴趣，所有工程规范与技术设计均收录于 [`docs/`](./docs/)：

| 文档 | 内容 |
| :--- | :--- |
| [开发、构建与打包指南](./docs/development.md) | 目录结构、统一版本号（`VERSION` / `TONEMAP_VERSION`）、Windows 本地构建打包与 CI 工作流 |
| [系统架构设计](./docs/architecture.md) | C++20 / WebView2 / WebGL2 三层架构、并发线程模型与内存/显存 LRU 管理 |
| [DSP 与 GPU 渲染算法](./docs/dsp-and-rendering.md) | 四大时频变换（SSWT / Morlet / Multi-Res / STFT）、LOD 迟滞、着色器与无损鉴定算法 |
| [通信协议规范](./docs/protocol.md) | 控制面 JSON-RPC 与 `tonemap://` 二进制瓦片（`TMT1` / `TMT2` / `TMS1`）协议 |
| [CLI 使用指南](./docs/cli.zh-CN.md) | `analyze` / `info` / `render` / `open` / `skill` 完整用法、JSON Schema 与 AI Agent 集成 |
| [编码规范与路线图](./docs/coding-standards.md) | C++20 / TypeScript 规范、跨平台边界与测试基线 |

---

## 开源协议与致谢

本项目基于 **GNU General Public License v3.0 (GPLv3)** 开源发布，详见 [LICENSE](./LICENSE)。

特别致谢 [FFmpeg](https://ffmpeg.org/)、[FFTW3](https://www.fftw.org/)、[VkFFT](https://github.com/DTolm/VkFFT)、[volk](https://github.com/zeux/volk)、[glslang](https://github.com/KhronosGroup/glslang)、[miniaudio](https://miniaud.io/)、[libpng](http://www.libpng.org/)、[Svelte 5](https://svelte.dev/) 与 [Tailwind CSS](https://tailwindcss.com/) 等优秀开源项目。
