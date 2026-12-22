# Tonemap 后续规划备忘录（Roadmap & Backlog）

本文档用于记录 Tonemap 在 **v1.1.3** 之后的潜在演进方向与功能想法。  
**说明**：以下条目均为候选规划与工程备忘，不承诺具体发布版本号或排期，未来将视实际使用需求、架构契合度与社区反馈按需筛选落地。

---

## 一、对比监听与多声道支持

### 1. A/B 双轨对比、差分频谱与盲听切换
- **按需零常驻加载**：平时单轨浏览保持零额外内存与渲染开销；按需载入对比轨 B，自动同步时间轴与缩放视野。
- **LUFS 自动响度匹配**：基于已计算的 `integratedLufs` 自动补偿 A/B 响度差，避免“响一点就觉得更好听”的错觉。
- **多种对比视图**：
  - **一键瞬切（A / B）**：快捷键无爆音无缝切换监听与频谱显示；
  - **垂直帘幕对比（Curtain Wipe）**：拖动竖向分割线左右对照两轨的频谱细节、滚降与瞬态锐度；
  - **差分频谱（A − B）**：以正负双极色阶直观呈现 EQ 改动、母带限幅损失或有损压缩丢掉的高频成分；
  - **相位对齐残差独听（Null Test / Delta Solo）**：实时聆听 `A − B` 差异信号。
- **简洁盲测模式（Blind Mode）**：一键隐藏文件名、编码格式与采样率标签并随机映射 X / Y，听辨后随时揭晓。

### 2. 5.0 / 5.1 / 7.1 与任意多声道自适应控制面
- **按声道数自适应展开**：单声道/立体声文件维持当前清爽的 5 键 `WASDX` 遥控盘；打开 `channels > 2` 环绕声或多轨母带时，在其正下方自动展开独立声道独听矩阵。
- **语义化声道布局**：读取 FFmpeg `ch_layout`（兜底标准 SMPTE 顺序）自动排布并标注 `L / C / R / LFE / Ls / Rs / SL / SR / BL / BR`（对 `LFE` 低音炮提供醒目视觉区分），支持数字键 `1`–`8` 一键独听对应声道、`S` 一键回全混音。
- **实时播放与表头贯通**：打通 `PlaybackEngine` 的 `ChannelMode::ChannelIndex` 居中监听（单看且单听中置人声 `C`、低音炮 `LFE` 或环绕 `Ls/Rs`），并同步扩展底部电平表的多声道柱状条与各声道削波计数。
- **按声道分块并行体检**：随着 5.1 / 7.1 声道采样量成倍增加且未来需要独立声道包络频谱，采用“顺序分块解码（每块 ~65,536 帧，控制内存峰值）+ 上限 4 核按声道并行（各声道无锁独立运行 K-weighting、True Peak、TT-DR 与各自 50% 重叠包络 FFT）+ 结尾按 BS.1770-4 权重聚合”架构，在不抢占首屏瓦片渲染的前提下把 7.1 全量体检压回 ~2 秒级。

### 3. 计算后端手选切换
- **GPU / CPU 后端面板**：允许在设置中显式切换计算后端（自动探测 / 独显 / 核显 / 强制 CPU）并查看实时瓦片渲染耗时与后端状态。

---

## 二、声学分析、批注与批量质检

### 4. 响度动态曲线叠加（Short-Term LUFS Timeline）
- 将 `AudioMetrics` 已经计算完成的 3 秒滑动 `shortTermLufs` 曲线，以可开关的半透明曲线层叠在顶部导览波形条上，一眼定位全曲动态起伏、副歌推高与过度压缩区间。

### 5. 时间 / 频率书签批注（Markers & Regions）
- 支持在频谱图上添加时间点标记与二维频段区域批注（如“齿音刺耳”“底鼓掩蔽”“16 kHz 转码截断”），支持 JSON / CSV / DAW Cue 互导。

### 6. 基频追踪曲线（F0 Pitch Contour）
- 在 2D 重分配脊线上可选叠加高精度单音基频轨迹与音分（`±cents`）偏离提示，辅助人声修音审听、乐器音准检查与声乐分析。

### 7. 文件夹批量母带质检抽屉（Batch QC）
- 拖入整张专辑或母带目录后，在桌面端一键并行扫描全部曲目，同屏对比 **LUFS / LRA / True Peak / DR / 削波数 / Hi-Res 鉴伪结论**，支持列排序、异常高亮、单击跳转审听，并导出 CSV / Markdown 质检报告。

### 8. 出版级频谱图导出（GUI & CLI）
- 在现有纯净像素 PNG 导出基础上，新增可选的**带坐标轴刻度、色标条（dB Colorbar）、曲目母带参数角标与批注**的报告级图像导出，以及 2D 频谱断面 CSV 数据导出。

### 9. 32-bit / 64-bit 浮点音频（f32 / f64）专项验证
- **异常浮点防护**：在解码/体检入口增加 `std::isfinite` 校验，防止个别 DAW 导出的 `NaN` / `±Inf` 采样污染 K-weighting IIR 滤波状态链。
- **超 0 dBFS 语义与可视化区分**：区分整数硬削顶与浮点未削顶超 0 dBFS（Over-0dBFS，提醒送入 DAC 播放时会削波但不与硬削顶混淆），并校验 `f64` 在位深展示与无损鉴伪中的口径。
- **实验室回归补齐**：在 `scripts/lab_calibration.py` 中新增 `pcm_f32le` / `pcm_f64le` 专项测试集（含 `+3 dBFS` 未削顶正弦、`NaN` 免疫、真 32f vs 16-in-32f 填充鉴伪）。

---

## 三、实时监听与跨平台桌面端

### 10. 实时系统音频回环监听（纯软件 Loopback，零硬件依赖）
- 基于 `miniaudio` 的 Windows 系统回环捕获（直接抓取本机播放器的系统混音输出，无需任何外置声卡或硬件），无需先下载/导出文件即可将 Tonemap 当作实时滚动频谱仪 + 2D RTA + 目标斜率仪 + 矢量示波器，用来顺手看网页、流媒体或本地播放器的实时频谱。

### 11. macOS 原生桌面宿主
- 新增 `host/macos/`（`WKWebView` + 自定义 `WKURLSchemeHandler` + CoreAudio），复用 `core/` 与 `web/`，结合 MoltenVK 或原生 Metal Compute 实现硬件加速，提供 Universal `.app` / `.dmg` 安装包。

### 12. Linux 原生桌面宿主
- 新增 `host/linux/`（`WebKitGTK` + 自定义 URI Scheme + ALSA/PulseAudio/PipeWire），原生对接 Vulkan Compute 驱动，提供 `AppImage` / `.deb` / Flatpak 发行包（Linux x64 独立 CLI 已先行发布）。

---

## 已发布里程碑记录

- **v1.0.0**：C++20 / FFmpeg / FFTW3 / WebView2 / WebGL2 桌面端与 `tonemap` CLI、SSWT / Wavelet / Multi-Res / STFT、Hi-Res 无损鉴伪、矢量示波器与带通独听。
- **v1.1.0**：Vulkan Compute 自动探测与异步预热、GPU Direct-FFT 稀疏粗 LOD 0/1 快路径、全频段双边界 VQT + 72 BPO + 2D 时频重分配默认开启、3 列空间声道监听矩阵与 `WASDX` 快捷键、底部对齐电平表与 2D 断面目标参考斜率线、EBU R128 LRA 与分声道峰值/削波、**55/55 实验室声学校准（含官方 EBU Tech 3341/3342 100% 合规与 8× 24 抽头 Kaiser True Peak）**、CLI 对齐以及全栈模块化重构。
- **v1.1.1**：全栈稳定性与审计加固——确定性 `Engine::shutdown()` 与宿主 `weak_ptr` 生命周期守卫、Vulkan 持久命令缓冲复用与 3 s 有限围栏超时、`ensure_buf` 1.5× 扩容修复、长音频 FLAC 尾部 sparse seek 校验与安全回退、首次 `Alt+Drag` 带通保留与 `doc_id` 校验、慢 RPC 移出 WebView2 UI 线程 + `scope_worker` 过期帧丢弃、短文件早到 metrics 缓冲与全路径异步序列校验、`SharedFrameCache` 引用计数独立取消、TileManager 联合内存账本与 512 MB 硬上限、空闲 rAF 自动休眠、True Peak EOF FIR 延迟 flush 与完整 CI 门禁。
- **v1.1.2**：全量音频体检单线程零损失提速 **1.68×**（立体声 4→2 FFT 频域线性复用、`TruePeakDetector` $O(1)$ 热区倒计时剪枝 + 镜像连续 FIR 环形缓冲、24-bit 全精度无分支 `fast_power_to_db`，96 kHz 4 分钟母带扫描由 `3.51 s` 降至 `2.09 s`）、新增 **`V`** 快捷键一键切换声像视图（同步全部 8 份语言包与快捷键面板）、Wavelet 与 STFT 独立持久化「平滑 / 2D 重分配」锐化偏好、2D 频谱断面非零 Tilt 增益自动联动竖直 `±3 dB` 参考走廊（精简冗余菜单）。
- **v1.1.3（当前版本）**：新增 `RX Classic`、`Ice` 与 `SoX` 共 9 套色板（前后端与 CLI 全链路对齐）；零成本扩展 FFmpeg 内置 39 种专业/发烧/影院音频扩展名及 11 种视频/媒体容器筛选，补齐 `wmalossless` / `als` / `dst` 无损编解码器识别，并从 `vcpkg.json` 移除未使用的 `mp3lame` 编码器依赖。
