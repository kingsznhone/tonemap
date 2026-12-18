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

- **Catch2 单元测试（`ctest --test-dir build/release`）**：
  1. Engine 并发异步瓦片、`generation_id` 取消、`TMS1` 示波器采样与全曲体检；
  2. LOD 金字塔全览至最精细层缩放一致性；
  3. 16-bit dBFS 量化编码/解码回环精度（误差 `< 0.003 dB`）；
  4. STFT / Multi-Res / Morlet Wavelet / SSWT 正弦波幅值与频率标定；
  5. `TMT1` 与 `TMT2` 小端序二进制瓦片序列化校验。
- **前端检查**：`cd web && npm run build` 执行 `tsc --noEmit && vite build` 零错误。

---

## 4. 版本路线图（Roadmap）

### Phase 1 — v1.0-rc（已完成，当前基准 `VERSION = 1.0.0-rc.1`）
- [x] `core`: FFmpeg 解码、FFTW3 四引擎瓦片金字塔（SSWT / Morlet Wavelet / Multi-Res / STFT）、`tonemap` CLI（`libpng` 无头 PNG 渲染 + JSON 体检）与 Catch2 单元测试
- [x] `core`: `miniaudio` 低延迟播放、A-B 循环、四阶巴特沃斯带通独听与音量控制
- [x] `core`: 单趟全曲体检（LUFS / Short-Term LUFS / True Peak / TT-DR / 波形 / Side 频谱 / 削波定位 / Hi-Res 无损鉴定）
- [x] `host`: Windows 原生 WebView2 宿主（`tonemap-gui`）、内嵌前端资源、自定义协议（`tonemap://app|tile|scope/*`）、原生拖放与外部浏览器链接处理
- [x] `web`: Svelte 5 + Tailwind v4 + WebGL2 渲染器（6 套色板、Mel/线性/对数刻度、立体声声像着色、实时相位示波器、2D 断面 Tilt+冻结、48 px 合一导览轨、谐波游标、框选测量尺 HUD、sRGB 所见即所得 PNG 导出）
- [x] 8 语种国际化（自动感知系统语言，默认回退英语）与「关于 Tonemap」弹窗
- [x] 统一版本控制（`VERSION` + `TONEMAP_VERSION`）、全静态单 EXE（GUI + CLI）、MSIX 双执行别名 + `install-dev-msix.ps1`、标准 Agent Skill（`skills/tonemap/SKILL.md`）与拆分式三平台 GitHub Actions CI

### Phase 2 — v1.1+（后续规划）
- [ ] macOS 原生 `WKWebView` 宿主与 `.app` / `.dmg` 打包
- [ ] Linux 原生 `WebKitGTK` 宿主与 `AppImage` / `.deb` 打包
- [ ] 按需零常驻 A/B 帘幕 / 差分频谱与残差独听（`A − B`）
- [ ] 文件夹批量质检抽屉（Batch QC 导出 CSV / Markdown）
- [ ] 时间/频率书签批注（Markers）与基频追踪曲线（F0 Contour）
