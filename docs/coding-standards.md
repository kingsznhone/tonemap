# 工程编码规范与版本路线图

本文档约定 Tonemap 的代码风格、跨平台红线、测试要求及实际开发进度。

---

## 1. C++20 编码规范（`core/` 与 `host/`）

- **标准与警告**：严格 C++20，MSVC `/W4`、GCC/Clang `-Wall -Wextra -Wpedantic` 保持零警告。
- **命名约定**：命名空间全小写（`tonemap`、`tonemap::dsp`、`tonemap::host`）；类型 `PascalCase`；函数与局部变量 `snake_case`；私有成员 `snake_case_`；常量 `kPascalCase`。
- **RAII 与实时音频线程**：所有 FFmpeg 对象必须用自定义删除器 `std::unique_ptr` 管理；`miniaudio` 实时回调严禁锁、动态内存分配与 I/O。
- **跨平台红线**：`core/` 严禁引入任何平台头文件；跨语言二进制协议一律固定宽度小端序逐字段序列化；源码统一 UTF-8（无 BOM）+ LF。

---

## 2. TypeScript / WebGL2 / Svelte 5 规范（`web/`）

- **严格类型**：启用 `"strict": true` 与 `"noUncheckedIndexedAccess": true`；8 语种字典以 `en.ts` 为 `TranslationKey` 唯一事实源编译期校验。
- **渲染循环隔离**：`web/src/renderer/` 为纯 TypeScript 模块，严禁依赖 Svelte 组件；`requestAnimationFrame` 与 `pointermove` 热路径保持零短命对象分配（Zero-GC）。
- **WebGL2 兼容**：着色器声明 `#version 300 es` 与 `precision highp float;`，核心路径不依赖非标准浮点纹理扩展。

---

## 3. 测试与验收基线

- **Catch2 单元测试（`ctest --test-dir build/release`，共 17 组）**：
  1. Engine 并发异步瓦片、`generation_id` / 视口切换取消、`TMS1` 示波器采样与全曲体检；
  2. LOD 金字塔（含 3 h / 24 h 超长音频 28 级金字塔）与稀疏粗 LOD 直算标定；
  3. 16-bit dBFS 量化编码/解码回环精度（误差 `< 0.003 dB`）；
  4. STFT / Multi-Res / VQT Morlet / SSWT / 2D 重分配正弦波幅值、瞬态锐化与 96 kHz 跨瓦片无缝边界校验；
  5. Vulkan Compute 自动硬件探测（拒绝软渲染/Dozen）与 8 组模式 CPU vs GPU 数值一致性校验；
  6. `TMT1` 与 `TMT2` 小端序二进制瓦片序列化校验。
- **前端检查**：`cd web && npm test && npm run build`（24 项 Node 单元测试 + `tsc --noEmit && vite build` 零错误）。

---

## 4. 版本路线图（Roadmap）

### Phase 1 — v1.0.0（已完成）
- [x] `core`: FFmpeg 解码、FFTW3 四引擎瓦片金字塔（SSWT / Morlet Wavelet / Multi-Res / STFT）、`tonemap` CLI（`libpng` 无头 PNG 渲染 + JSON 体检）与 Catch2 单元测试
- [x] `core`: `miniaudio` 低延迟播放、A-B 循环、四阶巴特沃斯带通独听与音量控制
- [x] `core`: 单趟全曲体检（LUFS / Short-Term LUFS / True Peak / TT-DR / 波形 / Side 频谱 / 削波定位 / Hi-Res 无损鉴定）
- [x] `host`: Windows 原生 WebView2 宿主（`tonemap-gui`）、内嵌前端资源、自定义协议（`tonemap://app|tile|scope/*`）、原生拖放与外部浏览器链接处理
- [x] `web`: Svelte 5 + Tailwind v4 + WebGL2 渲染器（6 套色板、Mel/线性/对数刻度、立体声声像着色、实时相位示波器、2D 断面 Tilt+冻结、48 px 合一导览轨、谐波游标、框选测量尺 HUD、sRGB 所见即所得 PNG 导出）
- [x] 8 语种国际化（自动感知系统语言，默认回退英语）与「关于 Tonemap」弹窗
- [x] 统一版本控制（`VERSION` + `TONEMAP_VERSION`）、全静态单 EXE（GUI + CLI）、MSIX 双执行别名 + `install-dev-msix.ps1`、标准 Agent Skill（`skills/tonemap/SKILL.md`）与拆分式三平台 GitHub Actions CI

### Phase 2 — v1.1.0（已完成，当前基准 `VERSION = 1.1.0`）
- [x] **Vulkan Compute 硬件计算核心**：`volk` 动态探测（独显 → 核显 → CPU FFTW3 兜底，拒绝软渲染与 Dozen 转译层）、`VkFFT` + 8 个内嵌 GLSL 450 着色器全引擎加速（10×–28× 提速）、零外部 DLL 依赖与状态栏实时硬件徽标
- [x] **2D 时频重分配默认开启**：覆盖 Wavelet VQT（`±45 ms` 物理时间 Halo + LOD 8–9 `~0.24 ms` 近景深度）、STFT 与三段多分辨率（Auger–Flandrin 三窗 + 帕塞瓦尔标定 + 12% 基底融合）
- [x] **变 Q 小波（VQT）与 Per-LOD 缩放自适应 STFT**：默认 `γ = 12 Hz` 消除低频底鼓模糊；按采样率归一化与逻辑 CSS 宽度对齐自适应窗长
- [x] **紧凑 2048 行 Mel 瓦片与 `8×` 零填充（`262144` FFT）**：彻底绕开 GPU 纹理高度上限并保持单块 `<= 2 MB`
- [x] **1 GB 内存 + 1 GB 显存双级缓存 & 跨瓦片无缝拼接**：`u_nextTileTex` + `texelFetch` 消除全模式水平接缝，视口切换实时中止过期在途瓦片
- [x] **超长多小时录播支持 & 零回跳播放定位**：28 级 LOD、持久化随机 Seek + 稀疏粗 LOD 快路径、响应式 `H:MM:SS` 时间轴，以及 `seek_epoch` 预填环形缓冲消除点击播放回跳

### Phase 3 — v1.2+（后续规划）
- [ ] macOS 原生 `WKWebView` 宿主与 `.app` / `.dmg` 打包
- [ ] Linux 原生 `WebKitGTK` 宿主与 `AppImage` / `.deb` 打包
- [ ] 设置面板 GPU 设备手选切换（自动 / 独显 / 核显 / 强制 CPU）
- [ ] 按需零常驻 A/B 帘幕 / 差分频谱与残差独听（`A − B`）
- [ ] 文件夹批量质检抽屉（Batch QC 导出 CSV / Markdown）
- [ ] 时间/频率书签批注（Markers）与基频追踪曲线（F0 Contour）
