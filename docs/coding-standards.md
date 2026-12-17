# 工程编码规范与版本路线图

本文档约定 Tonemap 的代码风格、跨平台开发红线、测试要求与分阶段里程碑。

---

## 1. C++20 编码规范（`core/` 与 `host/`）

### 1.1 语言与风格
- **标准**：严格使用 **C++20**，启用 `-Wall -Wextra -Wpedantic`（GCC/Clang）与 `/W4`（MSVC）。
- **命名约定**：
  - 命名空间：`tonemap`、`tonemap::dsp`、`tonemap::host`（全小写）
  - 类 / 结构体 / 枚举：`PascalCase`（如 `TileEngine`、`SpectrogramConfig`）
  - 函数 / 方法 / 局部变量：`snake_case`（如 `decode_chunk`、`sample_rate`）
  - 类私有成员变量：`snake_case_`（尾随下划线，如 `sample_rate_`）
  - 常量：`kPascalCase`（如 `kDbMin`、`kTileWidth`）
  - 文件名：`snake_case.hpp` / `snake_case.cpp`
- **所有权与 RAII**：
  - 禁止裸 `new` / `delete`；所有 FFmpeg 结构体（`AVFormatContext`、`AVCodecContext`、`AVFrame`、`AVPacket`、`SwrContext`）**必须**用自定义删除器的 `std::unique_ptr` 包装，确保任何异常或早退路径零内存泄漏。
- **音频线程铁律**：
  - `miniaudio` 实时回调中严禁动态内存分配、严禁 `std::mutex::lock()`、严禁打日志或文件 I/O。

### 1.2 三端跨平台红线
1. **`core/` 禁止引入平台头文件**：不得出现 `#include <windows.h>`、`#include <Cocoa/Cocoa.h>`、`#include <gtk/gtk.h>`。所有路径统一使用 `std::filesystem::path` 与 UTF-8 字符串转换（Windows 上务必把 `std::string` UTF-8 转为宽字符或直接传给支持 UTF-8 的 FFmpeg `avformat_open_input`）。
2. **数值与字节序显式化**：跨前后端传输的二进制结构体一律使用固定宽度类型（`uint32_t`、`uint16_t`、`double`），禁止直接 `memcpy` 未打包结构体（必须逐字段按小端序序列化，避免结构体填充字节差异）。
3. **文件编码与换行符**：统一使用 **UTF-8（无 BOM）** 与 **LF** 换行符。

---

## 2. TypeScript / WebGL2 编码规范（`web/`）

- **严格模式**：`tsconfig.json` 必须启用 `"strict": true` 与 `"noUncheckedIndexedAccess": true`。
- **渲染循环隔离**：
  - `web/src/renderer/` 不得依赖任何 UI 框架（React/Vue/Svelte），保持为纯 TypeScript + WebGL2 模块，通过轻量事件回调向外暴露十字准星读数与 FPS/显存诊断。
- **零垃圾回收抖动（Zero-GC Hot Path）**：
  - `requestAnimationFrame` 主渲染循环和鼠标 `pointermove` 回调中，禁止每帧创建临时数组、临时 `Float32Array` 或大量短命对象；矩阵和读数对象须提前预分配复用。
- **WebGL2 兼容红线**：
  - 着色器声明 `#version 300 es`，片元着色器默认 `precision highp float;`。
  - 核心渲染路径不得强依赖任何非核心 WebGL2 扩展（确保 Windows WebView2、macOS WKWebView、Ubuntu WebKitGTK 行为完全一致）。

---

## 3. 测试与验收基线

1. **Core 单元测试（CTest / Catch2）**：
   - 正弦波合成测试：生成 `1000 Hz @ 0 dBFS` 与 `-60 dBFS` 合成信号，验证 `TileEngine` 在 `hann` / `blackman_harris` / `flat_top` 下的峰值频率误差 `< 1 bin`、幅值读数误差 `< 0.1 dB`。
   - 量化回环测试：验证 `encode_db -> RG8 -> decode_db` 全量程 `[-160, +20] dBFS` 最大误差 `< 0.003 dB`。
   - 取消与并发安全测试：高频切换 `generation_id` 与并发瓦片请求下通过 ASan / TSan 无数据竞争与泄漏。
2. **性能目标（桌面中端 8 核机器基准）**：
   - 4 分钟 FLAC（44.1kHz 16-bit）打开至 `LOD 0` 首屏出图：`< 150 ms`。
   - 局部放大触发 `LOD_max`（93.75% Overlap）视口重算：`< 80 ms`。
   - 拖动 Floor/Ceiling/Gamma 与滚轮缩放：稳定 `60 ~ 120 fps`。

---

## 4. 版本路线图（Roadmap）

### Phase 1 — MVP（可交互原型）
- [x] 项目架构、协议与算法规范定稿（`docs/`）
- [ ] `core`: FFmpeg 音频解码 + `PocketFFT/FFTW3` 瓦片引擎 + `tonemap-cli` 自检工具
- [ ] `host`: 原生跨平台 WebView 宿主（Windows WebView2 优先跑通，同步预留 macOS/Linux 接口）+ `tonemap://` 自定义协议
- [ ] `web`: WebGL2 Tone Mapping 频谱画布（缩放、平移、实时 Floor/Ceiling/Gamma、6 套科学色板、Linear/Log 刻度、十字准星读数）
- [ ] 文件拖拽打开 & 原生文件选择对话框

### Phase 2 — v0.2（听觉联动与专业分析）
- [ ] `miniaudio` 播放引擎接入：点击即播、实时同步游标、框选 A-B 循环
- [ ] 频段带通独听（Bandpass Solo）
- [ ] 右侧实时 2D 频谱断面图 + 全曲峰值/平均包络线
- [ ] 声道切换（L / R / Split / Mid / Side）与音频体检仪表盘（LUFS / True Peak / DR / 削波标记）
- [ ] 高清矢量坐标轴 PNG/WebP 导出

### Phase 3 — v0.3+（发烧友进阶特性）
- [ ] 双文件 A/B 对比与差值频谱（Diff Spectrogram）
- [ ] 多分辨率 STFT / CQT（恒 Q 变换）与重分配频谱图（Reassigned Spectrogram）
- [ ] 自定义色板编辑器与批量文件夹扫描报告
- [ ] macOS `.dmg` 与 Ubuntu `AppImage/.deb` GitHub Actions 全自动构建发布
