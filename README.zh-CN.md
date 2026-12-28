<div align="center">
  <img src="./web/src/assets/tonemap-icon.png" alt="Tonemap" width="112" height="112" />
  <h1>Tonemap</h1>
  <p>
    <em>See what sound actually looks like.</em>
  </p>
  <p>
    <strong>新一代高性能 GPU 音频频谱、母带分析与 AI 声学命令行工具</strong>
  </p>

  <p>
    <a href="./README.md">English</a> &nbsp;|&nbsp; <strong>简体中文</strong>
  </p>

  <p>
    <a href="https://github.com/kingsznhone/tonemap/releases"><img src="https://img.shields.io/badge/version-v1.3.0-f59e0b?style=flat-square" alt="Version v1.3.0" /></a>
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
  <img src="./docs/images/overview.webp" alt="Tonemap 主界面：2D 重分配小波频谱、带 Tilt 目标走廊的 2D 断面、φ 相位色带与 EBU R128 体检" width="100%" />
  <p><sub>Vulkan + WebGL2 240 fps 实时频谱全景 · 2D 重分配 VQT · 实时 2D 断面与 φ 相位色带 · 91/91 实验室校准 EBU R128 体检</sub></p>
</div>

<table>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/waveform.webp" alt="全硬件 WebGL2 高精度波形视图、dBFS 纵轴与极光空间频谱" width="100%" /><br />
      <sub><strong>WebGL2 高精度波形视图（Tab）&amp; 极光空间频谱</strong><br />零 dFdx 抖动 GPU 波形、线性/dBFS 纵轴自适应刻度、4× Lanczos-3 采样点与削波高亮</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/stereo-pan.webp" alt="立体声声像着色、极光空间频谱与李萨如相位示波器" width="100%" /><br />
      <sub><strong>立体声声像着色（V）&amp; 李萨如相位示波器</strong><br />左青 / 中金 / 右品红透视声场能量分布，联动 240 Hz 极光声场与相位相关性</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/hires-harmonics.webp" alt="真假 Hi-Res 与无损鉴伪及 2D 断面多峰标注" width="100%" /><br />
      <sub><strong>真假 Hi-Res / 无损鉴伪 &amp; 2D 多峰标注</strong><br />一眼识破 24.7 kHz 升频断崖切频，支持 Top 1–3 实时峰值追踪</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/bandpass-solo.webp" alt="48 dB/oct 实时带通扫频独听、0.1 BPM 选区浮窗与 96 BPO 小波" width="100%" /><br />
      <sub><strong>无级扫频带通独听 &amp; 0.1 BPM 选区测量尺</strong><br />12/24/48 dB/oct 实时频带听诊，联动 A-B 均谱 2D 断面与 96 BPO VQT</sub>
    </td>
  </tr>
</table>

---

## 核心亮点

- **自动探测 Vulkan Compute GPU 计算核心（零外部依赖 + CPU 无缝兜底）**
  - 运行期通过 `volk` 动态探测硬件 GPU（**原生独显 → 原生核显 → 自研 CPU AVX2+FMA / Apple vDSP / PFFFT 兜底**，严格剔除 `llvmpipe` 等软渲染器与 D3D12 转译层），无静态 `vulkan-1.dll` 依赖，配备**全栈后台异步预热**与**磁盘持久化 `VkPipelineCache`**；
  - 基于 `VkFFT`、**512 MB 显存常驻 PCM LRU 缓存与着色器原地混音**（`W/A/S/D/X/V` 切声道 0 字节 PCIe 上传）、内嵌 GLSL 450 计算着色器及 **Direct-FFT 稀疏粗 LOD 0/1 快路径**，2D 时频重分配、三段多分辨率 STFT 与变 Q 小波端到端提速 **10×–28×**，状态栏实时显示加速硬件徽标（`VK · <GPU>` / `CPU`）。
- **全频带双界变 Q 小波（VQT）与对称 2D 时频重分配（按 `T` 一键切换）**
  - **2D 时频重分配变 Q 小波（VQT + 2D 重分配，默认开启）**：采用每八度连续 `sr_oct` 过渡的全频带双界 VQT 与 4 档单调收敛预设（`0` 关闭 / `6` 温和 / `12` 均衡 [默认] / `20` 激进），支持音高网格 `48 / 72 [默认] / 96 BPO`、Q 值预设 `12 / 24 [默认] / 36 / 48`、`~0.24 ms` 近景 LOD 8–9 与 `±45 ms` 物理时间 Halo，默认开启 **2D 时频重分配**（可切换「平滑」，且与 STFT 引擎各自独立持久化记忆）；
  - **对称 STFT 系列**：内置 **三段相对窗长多分辨率 STFT**（`<750 Hz: 2×`、`750 Hz–3 kHz: 1×`、`>3 kHz: ½×`）与 **经典 STFT**——支持 **Per-LOD 缩放自适应窗长** 与 **Auger–Flandrin 2D 时频重分配**（STFT 默认「平滑」，与小波独立存储），按采样率自动归一化，支持 `128–32768` 窗长、最高 **`8×` 零填充（262144 点 FFT）** 紧凑 2048 行 Mel 瓦片与 5 种窗函数。
- **WebGL2 GPU 实时色调映射 & 超长多小时录播原生支持**
  - **240 fps 非线性阻尼平滑缩放与平移**（`ViewportAnimator`，可在偏好设置 `⚙` 开关并遵循系统 `prefers-reduced-motion`，静止空闲自动休眠至 `0%` GPU 渲染），内置 **播放头追踪**（`F` / `Shift+F` 在 `10%–90%` **平滑锁定** 与 **翻页模式** 间一键切换）、**零黑屏双代际瓦片无缝接管**、分层有界 LRU 缓存（**1 GB C++ 瓦片缓存 + 512 MB PCM 缓存 + 512 MB WebGL2 瓦片账本**）与跨瓦片水平无缝拼接；拖动 `Floor` / `Ceiling` / `Gamma` 或切换 9 套科学与母带色板零重算延迟，所见即所得导出高清 PNG；
  - 专为 **3–24 小时超长音频** 优化：28 级 LOD 金字塔、独立持久化随机 Seek 解码器、Direct-FFT 粗 LOD 快路径（单块内存 `< 0.5 MB`），配套响应式 `H:MM:SS` 防重叠时间标尺；
  - 一键切换 **Mel / 线性 / 对数** 频率刻度（`1 / 2 / 3`），支持钢琴音高网格、**谐波泛音游标**（`H` 开关、`Ctrl+H` 十二平均律半音吸附、`Shift+H` 图钉锁定 `½f` 与 `2f–8f`）以及 **`Tab` 主舞台高精度时域波形视图**（世界坐标锁定 Peak + 渐隐 RMS 三线性 Mipmap、`Alt+滚轮` / `Alt+↑↓` 纵向振幅缩放、`±0 dBFS` 红线与浮点过曝高亮、全采样率自适应深缩放至独立 PCM 采样点与 4× Lanczos-3 模拟真峰值曲线）。
- **极光空间频谱、全频段相位相关性色带与频带联动计量**
  - **极光声场（Aurora Spatial Spectrogram，快捷键 `C`）**：点击或按 **`C`** 键在 **2D 频谱断面** 与 **极光声场（`L–C–R` 声像 × 频率 1:1 对齐）** 间秒切，配备专属右键配置与底部快切：支持 **频率彩虹 / 声像 L·C·R** 双着色模式（与主图声像热图 100% 同色系）、**快 / 标准 / 慢** 三档双缓冲无残影余辉与极光辉光开关；
  - **2D 频谱断面与全频段相位相关性色带**：支持 Mid `(L+R)` / Side `(L−R)` / `L` / `R` 曲线、**三态合一主曲线**（播放实时瞬态 / 暂停悬停频谱图即时瞬态 / 暂停离图或按住 `Ctrl`/`Alt` 拖动选区时自动切为 `单线`·`L/R`·`M/S` **A-B 选区平均谱**，并支持 240 fps 带通高亮阴影）、紧凑分组包络矩阵与 **Top 1/2/3 多主峰自动防重叠标注**、右缘 `8 px` **全频段相位相关性色带（`φ`）**、**Tilt 斜率补偿**（`0..+7.5 dB/oct` 自动联动竖直 `±3 dB` 参考走廊）、直接悬停读数（`Freq · Pitch · dBFS · φ`）与跨曲 **Freeze** 冻结对比；
  - **三列空间声道监听矩阵与频带联动示波器**：`W / A / S / D / X` 实时无锁路由（`L` | `Mid` / `Mix` / `Side` | `R`），**120 Hz 李萨如相位示波器**自动跟随 `Alt+Drag` 带通选区（`12 / 24 / 48 dB/oct`），配合底部与 2D 断面共享单次播放 RTA 帧的列对齐 **实时电平表**。
- **全曲合一导览轨、EBU R128 LRA 与原位同构音频体检**
  - 顶部 48 px 导览轨集 **频谱缩略图 + Peak/RMS 波形 + EBU R128 短期 LUFS + `-14 LUFS` 参考线 + 分声道着色削波钉**（`L` 青色 / `R` 品红 / `L+R` 白色，支持一键显隐总览红线）于一体，滚轮流畅缩放，点击红钉一键定位失真瞬间；
  - **AVX2+FMA 加速单趟后台体检**（4 分钟 48 kHz 约 `0.35 s`，4 分钟 192 kHz Hi-Res 母带仅 `1.45 s`），采用宽敞 **2×2 核心指标网格**（**积分响度 / LRA / 波峰因数 / TT-DR**）、常驻 **5 频段能量占比彩条**、**`峰值与削波` 表**（`CH | RMS | 真峰值⇄峰值 | 削波`，点击一键切换真峰值/样本峰值）以及 **Hi-Res / 无损提示性鉴定**（有效位深、实测带宽、砖墙切频与超声峰值）。
- **听觉联动、多核局部选区分析与精密操控**
  - 点击即播，`Alt+Drag` 框选 **A-B 循环与无级实时带通扫频听诊**（`12 / 24 / 48 dB/oct` 巴特沃斯滚降，2D 断面同步支持直接滚轮缩频与 `Alt/Ctrl+拖拽` 带通边界编辑），`Ctrl+Drag` 仅框选时间，支持 **3×3 修饰键双击矩阵**（`Ctrl+双击` 当前视野时间选区、`Alt+双击` 当前视野带通独听）、**拖拽实时追踪选区边界与 5 ms 防爆音微淡入**；
  - 框选 A-B 区间后，通过 **多核并行分片 + 全频段选区缓存 + 长视频隔离流式工作线程**（192 kHz 30 s 选区仅约 `36 ms`），将「音频体检」全卡**原位青色高亮覆写**为选区数据（零页面跳动，含局部 LUFS、`≥ 3 s` 选区 LRA / DR、分声道 RMS 与真峰值、5 频段占比及带通隔离能量/响度/真峰值）。
  - 完整母带操作手感：`200% (+6 dB)` 音量滑块与 `%` ↔ `dB` 切换、`R` 循环开关、`F` / `Shift+F` 播放头追踪、`I / O / P` 布局面板显隐、`← / →` 音频快退/快进（`Ctrl+方向键` 平滑二维平移、`Alt+方向键` 时频缩放），配套可视化 **快捷键弹窗**、状态栏控件实时悬停说明与框选精密测量尺 HUD（实时换算 `Δt`、频率、半速/倍速 `0.1 BPM` 与音程）。
- **8 种语言 · 全格式 · 100% 本地离线**
  - 内置 **简体中文 / 繁體中文 / English / 日本語 / 한국어 / Deutsch / Français / Español**，启动自动跟随系统语言；
  - 基于 FFmpeg 原生覆盖录音室、发烧母带、影院与消费级全生态音频格式（FLAC、WAV、AIFF、CAF、W64/RF64、ALAC、APE、WV、TAK、TTA、SHN、DSF/DFF、AC3/EAC3、DTS、TrueHD/MLP、MP3、AAC、Opus、OGG、WMA 等 39 种音频扩展名及主流影音容器），零数据上传。

---

## 实验室声学校准（71/71 全项通过）

Tonemap 核心 DSP 经由 71 项自动化实验室校准测试套件（[`scripts/lab_calibration.py`](./scripts/lab_calibration.py)）持续验证：

- **官方 EBU Tech 3341 / 3342 合规**：积分响度 LUFS **100% 通过**（全项误差 `±0.05 LU` 内，含 5.0 与 5.1 环绕声 `-0.02 LU`）；响度范围 LRA 广播样片误差 `±0.02 LU`、5 / 10 / 15 / 20 LU 标准向量误差 `0.00 LU`；8× 24 抽头 Kaiser 窗真实峰值 ISP `9/9` 全过（`seq-3341-15..18` 全部 `0.00 dBTP`、`seq-3341-19` `+3.01 dBTP`，全部 9 项落在 `±0.13 dBTP` 内）。
- **跨采样率与频谱斜率精度**：`44.1 / 48 / 96 / 192 kHz` K 加权跨采样率一致性 `±0.04 LU`；粉红 / 布朗噪声频谱斜率误差 `+0.04 dB` / `0.00 dB`。
- **GPU–CPU 像素一致、浮点硬化与鉴伪精度**：**Vulkan GPU vs CPU AVX2+FMA 2D-VQT 像素 MAE = `0.00`**；**16/16** IEEE `f32`/`f64` 专项（`+3 dBFS` 超 0 精度、`NaN/±Inf` 邻近插值免疫、`64-bit float` 口径、`16-in-32f` 套壳检出）；真假 Hi-Res 与伪造无损鉴伪判定 **6/6** 全中。

---

## 为 AI Agent 而生的命令行声学专武（`tonemap` CLI）

除了桌面 GUI，Tonemap 还内置与核心 DSP 引擎同源的 `tonemap` 命令行工具，让多模态 AI 助手、自动化质检流水线与批量脚本真正“听懂并看懂”本地音频：

```bash
# 查看版本号及自动探测的计算后端（Vulkan GPU 或 CPU AVX2+FMA/vDSP/PFFFT）
tonemap version --pretty

# 极速探测音频元数据（< 5 ms）
tonemap info track.flac --json

# 全曲母带体检（LUFS / LRA / L&R 分声道峰值削波 / 无损鉴伪 / 8 频段 / 低频 M/S）输出 JSON
tonemap analyze ./album -r --pretty -o report.json

# 无头渲染高分辨率频谱 PNG（默认开启 2D 时频重分配）
tonemap render track.flac -o spec.png --mode reassigned --bpo 72 --vqt-gamma 12 --scale mel --palette inferno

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
| [DSP 与 GPU 渲染算法](./docs/dsp-and-rendering.md) | Vulkan Compute / CPU AVX2+FMA・vDSP・PFFFT、全频带双界 VQT、2D 重分配、多分辨率 STFT、WebGL2 着色器与无损鉴定 |
| [通信协议规范](./docs/protocol.md) | 控制面 JSON-RPC 与 `tonemap://` 二进制瓦片 / 表头 / 波形（`TMT1` / `TMT2` / `TMS1` / `TMR1` / `TMW1`）协议 |
| [CLI 使用指南](./docs/cli.zh-CN.md) | `analyze` / `info` / `render` / `open` / `skill` / `version` 完整用法、JSON Schema 与 AI Agent 集成 |
| [编码规范](./docs/coding-standards.md) | C++20 / TypeScript 规范、跨平台边界与测试基线 |
| [更新日志](./CHANGELOG.md) | 从 v1.0.0 至 v1.3.0 的完整版本变更记录 |
| [后续规划备忘录](./docs/roadmap.md) | 候选演进方向备忘（A/B 对比、5.1/7.1 多声道监听、批量质检、macOS/Linux 宿主，不承诺版本号） |

---

## 开源协议与致谢

本项目基于 **GNU General Public License v3.0 (GPLv3)** 开源发布，详见 [LICENSE](./LICENSE)。项目维护者保留在官方应用商店与商业渠道以独立协议二次分发的权利；提交 PR 前请参阅 [CONTRIBUTING.md](./CONTRIBUTING.md)。

特别致谢 [FFmpeg](https://ffmpeg.org/)、[PFFFT](https://bitbucket.org/jpommier/pffft/)、[VkFFT](https://github.com/DTolm/VkFFT)、[volk](https://github.com/zeux/volk)、[glslang](https://github.com/KhronosGroup/glslang)、[miniaudio](https://miniaud.io/)、[libpng](http://www.libpng.org/)、[Svelte 5](https://svelte.dev/) 与 [Tailwind CSS](https://tailwindcss.com/) 等优秀开源项目。

---

## Star 趋势

<div align="center">
  <p>
    <a href="https://github.com/kingsznhone/tonemap/stargazers">
      <img src="https://img.shields.io/github/stars/kingsznhone/tonemap?style=for-the-badge&logo=github&color=f59e0b" alt="GitHub Stars" />
    </a>
  </p>
  <a href="https://www.star-history.com/#kingsznhone/tonemap&Date">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date&theme=dark" />
      <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date" />
      <img alt="Star History Chart" src="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date" />
    </picture>
  </a>
</div>
