# Tonemap 开发、构建与打包指南

本文档面向项目贡献者与开发者，汇总仓库目录结构、统一版本号机制、本地开发/静态检查/单元测试/实验室校准/打包命令以及 GitHub Actions CI 工作流。

相关技术文档：
- 系统架构与线程/缓存模型：[architecture.md](./architecture.md)
- DSP 时频变换、WebGL2 渲染与计量规范：[dsp-and-rendering.md](./dsp-and-rendering.md)
- JSON-RPC 与 `tonemap://` 二进制协议：[protocol.md](./protocol.md)
- `tonemap` CLI 手册与 JSON Schema：[cli.zh-CN.md](./cli.zh-CN.md) / [cli.md](./cli.md)
- 代码规范与测试基线：[coding-standards.md](./coding-standards.md)
- 性能检查与优化记录：[performance-review.md](./performance-review.md)

---

## 1. 目录结构

```text
tonemap/
├── VERSION                    # 统一版本号唯一事实源（可由环境变量 TONEMAP_VERSION 覆盖）
├── CMakeLists.txt             # 顶层 CMake 构建入口（解析 VERSION / TONEMAP_VERSION）
├── CMakePresets.json          # Ninja + vcpkg 构建预设（debug / release，全静态链接）
├── vcpkg.json                 # C++ 第三方依赖清单（FFmpeg / PFFFT / Vulkan-Headers / volk / glslang / VkFFT / libpng / miniaudio / nlohmann-json / Catch2 / WebView2 / WIL）
├── cmake/ci-triplets/         # Release-only vcpkg triplet 覆盖配置
├── LICENSE                    # GNU General Public License v3.0 (GPLv3)
├── .github/workflows/         # test.yml 与 release.yml 拆分的手动 / Release 三平台矩阵
├── core/                      # 纯 C++20 引擎库、tonemap CLI 与 Catch2 单元测试
│   ├── include/tonemap/       # 公共头文件（types.hpp / engine.hpp / dsp.hpp / audio_metrics.hpp 等）
│   ├── src/
│   │   ├── dsp/               # fft_backend · fft_avx2 · dsp_internal (MorletBankPlan) · dsp · dsp_stft · dsp_multires · dsp_wavelet
│   │   ├── metrics/           # metrics_internal · audio_metrics_full · audio_metrics_selection · audio_authenticity
│   │   ├── vulkan/            # vulkan_compute · vulkan_context · vulkan_stft · vulkan_wavelet · 9 GLSL 450 shaders
│   │   ├── cli/               # cli_main · cli_common · cli_cmd_analyze · cli_cmd_render · cli_png_render · embedded skill
│   │   └── *.cpp              # engine.cpp · audio_decoder.cpp · playback_engine.cpp
│   └── tests/                 # test_helpers.hpp · types_and_metrics · dsp_stft · dsp_wavelet · engine_playback · vulkan_compute · stereo_scope · fft_backend · scope_benchmark
├── host/                      # 原生桌面宿主（Win32 WebView2 · win32_uri_router · win32_dialogs · win32_utf8 · rpc_dispatcher · 内嵌前端资源）
├── packaging/msix/            # MSIX 清单模板与多 DPI 商店资产生成器
├── tests/fixtures/weird_audio/# Git 跟踪的 12 份异常格式与极端信号合成样本（~668 KB，供 CI 回归）
├── scripts/
│   ├── lab_calibration.py     # Wave 3 实验室声学校准与 BS.1770-4 / EBU R128 合规测试套件
│   ├── weird_samples_test.py  # 异常格式/极端信号端到端与 GPU/CPU 差分回归套件（纯标准库，接入 CI）
│   ├── generate_weird_fixtures.py # 合成 tests/fixtures/weird_audio/ 样本的复现脚本
│   ├── package-windows.ps1    # Windows 便携单文件（GUI + CLI）与 MSIX 一键打包脚本
│   └── install-dev-msix.ps1   # 本地开发者模式一键注册覆盖开发版 MSIX 脚本
├── skills/tonemap/SKILL.md    # 官方 Agent Skill（同时编译期自动内嵌至 tonemap CLI）
├── docs/                      # 架构、协议、DSP、CLI、开发指南、性能检查与 README 展示图
└── web/                       # Svelte 5 + Tailwind v4 + TypeScript 7 WebGL2 前端
    ├── tests/                 # Node 原生测试套件（62 项单元测试）
    └── src/
        ├── bridge/            # client.ts · protocol.ts · prefs.ts · frame_cache.ts (SharedFrameCache)
        ├── i18n/              # 8 语种模块化字典与系统语言检测
        ├── renderer/          # 纯 TS WebGL2 / 覆盖层 / 频率标尺 (`freq_scale.ts`) / 时钟 (`playback_clock.ts`) / RTA (`rta_feed.ts`) / 平滑缩放 (`viewport_animator.ts`) / 跟随 (`playhead_follow.ts`) / 断面 (`slice_*.ts`) / 导览轨内核
        └── ui/                # Inspector.svelte · shortcuts.ts · prefs_store.svelte.ts · dialog_action.ts · export_actions.ts · formatters.ts · chrome/ · cards/ · menus/
```

---

## 2. 统一版本号机制

全仓库（C++ `tonemap` CLI / Windows `.exe` 文件属性 / MSIX 清单 / 前端关于弹窗 / 打包文件名）共用单一版本源，解析优先级如下：

1. **环境变量 `TONEMAP_VERSION`**（最高优先级，自动去除可选前导 `v`，如 `TONEMAP_VERSION=v1.2.8` → `1.2.8`）；
2. **仓库根目录 [`VERSION`](../VERSION)** 文件（本地开发默认读取）。

---

## 3. Web 前端工具链与检查命令（`web/`）

前端使用 **TypeScript `7.1.2`**、**Svelte `5.63`**、**Tailwind CSS `v4`**、**Vite `8.4`**，配套现代静态检查与格式化工具链：
- **`oxlint` `v1.99`**（`web/.oxlintrc.json`，`--deny-warnings` 严格零告警）；
- **`svelte-check` `v4.8`** + **`@sveltejs/ts-content-mapper`**（兼容 TypeScript 7 的 Svelte 模板与脚本全量类型检查）；
- **`prettier` `v3.10`** + **`prettier-plugin-svelte` `v4.2`**（`web/.prettierrc.json` 统一代码格式）。

```powershell
cd web
npm ci
npm run format:check   # Prettier 格式校验（自动修复可用 npm run format）
npm run lint           # oxlint --deny-warnings src tests
npm run check          # svelte-check --tsconfig ./tsconfig.json
npm test               # Node 单元测试（62/62 全部通过）
npm run build          # svelte-check + vite build（产出 web/dist 供宿主内嵌）
cd ..
```

---

## 4. C++ 本地构建、Catch2 单元测试与打包（Windows）

前置依赖：Visual Studio 2022+（MSVC C++20）、CMake、Ninja、vcpkg、Node.js 22+、Python 3.10+（运行校准脚本）、Windows SDK（`makepri.exe` / `makeappx.exe`，打包 MSIX 时使用）。**无需预先安装 LunarG Vulkan SDK**：`vulkan-headers`、`volk`、`glslang`、`vkfft` 均由 vcpkg 自动拉取静态构建，运行期动态探测 `vulkan-1.dll`（可通过 `-DTONEMAP_ENABLE_VULKAN=OFF` 在构建期关闭）。

在原生 `x64 Native Tools Command Prompt` 或导入 `vcvars64.bat` 的 Shell 中执行：

```powershell
# 0. 如在普通 PowerShell 中未加载 MSVC 环境，先导入 vcvars64.bat（路径按本机 VS 版本调整）
cmd /c 'call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" && set' |
  ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') } }

# 1. 安装 C++ 静态依赖（首次执行，或更新 vcpkg.json 后）
vcpkg install --triplet x64-windows-static --overlay-triplets=cmake/ci-triplets --x-install-root=vcpkg_installed

# 2. 构建发布版（core + CLI + host + tests）并运行 Catch2 单元测试（36/36 通过）
cmake --preset release
cmake --build --preset release --parallel
ctest --test-dir build/release --output-on-failure

# 3. 运行 Wave 3 实验室声学校准与 BS.1770-4 / EBU R128 合规测试套件
#    - 自动运行 Suite A（解析矢量）、Suite B（粉红/布朗斜率与 GPU/CPU 像素一致性）、
#      Suite E（IEEE Float32/64 抗过曝与 NaN 容错）、Suite F（TT-DR / 高频与多核边界 ISP / 5.1 声道加权 / 多核与选区一致性 / Butterworth 12/24/48 dB/oct 带通）、
#      Suite C（materials/authenticity_tests/ 若存在）及 Suite D（materials/ebu-r128/ 若存在）
#    - 放入官方 EBU Tech 3341 / 3342 WAV 测试包至 materials/ebu-r128/ 后可完整验证 91/91 项指标
python scripts/lab_calibration.py

# 4. 一键打包 Windows 单文件便携版（GUI + CLI）与 Microsoft Store MSIX
#    - 仅打包便携版可加 -SkipMsix
#    - 微软商店身份自动读取 git 忽略的 packaging/msix/msstore.local.json
#    - 可通过 $env:TONEMAP_VERSION 临时覆盖版本号
.\scripts\package-windows.ps1

# 5. 本地开发者模式一键注册/覆盖安装开发版 MSIX（自动注册 tonemap 与 tonemap-gui 到用户 PATH）
.\scripts\install-dev-msix.ps1
```

---

## 5. GitHub Actions CI 工作流

仓库工作流拆分为两套，共享同一套 Release-only vcpkg 二进制缓存，所有 Artifact 统一保留 `1` 天：

- **[`.github/workflows/test.yml`](../.github/workflows/test.yml)**（`push` / `pull_request` / 手动触发）：三平台测试矩阵（`web` 前端类型检查与构建 + Windows / macOS / Linux `Catch2` 单元测试与 CLI 冒烟；macOS 侧通过 `cmake/ci-triplets/arm64-osx.cmake` 为 `ffmpeg` 单独启用 **LGPL-2.1+ 动态链接 `.dylib`**，搭配系统原生 `Accelerate/vDSP` 与 `@executable_path/../Frameworks` RPATH，并在 CI 中用 `otool -L` 校验动态链接关系）；
- **[`.github/workflows/release.yml`](../.github/workflows/release.yml)**（`release: [published]` 或手动 `workflow_dispatch`）：从 Release Tag / 手动输入 / `VERSION` 解析 SemVer，构建并上传公开产物至 GitHub Release：
  - Windows 通过 `-SkipMsix` 产出双便携单文件 EXE（`Tonemap-<ver>-win64-portable.exe` 与 `tonemap-<ver>-win64-cli.exe`）；
  - Linux (`x64`) 产出 `tonemap` CLI 压缩包（`Tonemap-<ver>-linux-x64.tar.gz`）；
  - macOS 不在 Release 中分发未签名二进制（保留于 `test.yml` 验证跨平台编译与单元测试，用户可按需从源码构建）；
  - Microsoft Store `.msix` 不在 CI 中生成，仅在本地通过 `scripts/package-windows.ps1` 结合未跟踪的 `packaging/msix/msstore.local.json` 打包并上传 Partner Center。
