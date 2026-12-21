# Tonemap 开发、构建与打包指南

本文档面向项目贡献者与开发者，汇总仓库目录结构、统一版本号机制、本地开发/测试/打包命令以及 GitHub Actions CI 工作流。

相关技术文档：
- 系统架构与线程/缓存模型：[architecture.md](./architecture.md)
- DSP 时频变换、WebGL2 渲染与无损鉴定算法：[dsp-and-rendering.md](./dsp-and-rendering.md)
- JSON-RPC 与 `tonemap://` 二进制协议：[protocol.md](./protocol.md)
- `tonemap` CLI 手册与 JSON Schema：[cli.zh-CN.md](./cli.zh-CN.md) / [cli.md](./cli.md)
- 代码规范与测试基线：[coding-standards.md](./coding-standards.md)

---

## 1. 目录结构

```text
tonemap/
├── VERSION                    # 统一版本号唯一事实源（可由环境变量 TONEMAP_VERSION 覆盖）
├── CMakeLists.txt             # 顶层 CMake 构建入口（解析 VERSION / TONEMAP_VERSION）
├── CMakePresets.json          # Ninja + vcpkg 构建预设（debug / release，全静态链接）
├── vcpkg.json                 # C++ 第三方依赖清单（FFmpeg / FFTW3 / Vulkan-Headers / volk / glslang / VkFFT / libpng / miniaudio / nlohmann-json / Catch2 / WebView2 / WIL）
├── cmake/ci-triplets/         # Release-only vcpkg triplet 覆盖配置
├── LICENSE                    # GNU General Public License v3.0 (GPLv3)
├── .github/workflows/         # test.yml 与 release.yml 拆分的手动 / Release 三平台矩阵
├── core/                      # 纯 C++20 引擎库（含 src/vulkan/ 计算核心与内嵌 GLSL 450 着色器）、tonemap CLI 与 Catch2 单元测试
├── host/                      # 原生桌面宿主（Win32 WebView2 + 内嵌前端资源 + .rc 版本信息）
├── packaging/msix/            # MSIX 清单模板与多 DPI 商店资产生成器
├── scripts/
│   ├── package-windows.ps1    # Windows 便携单文件（GUI + CLI）与 MSIX 一键打包脚本
│   └── install-dev-msix.ps1   # 本地开发者模式一键注册覆盖开发版 MSIX 脚本
├── skills/tonemap/SKILL.md    # 官方 Agent Skill（同时编译期自动内嵌至 tonemap CLI）
├── docs/                      # 架构、协议、DSP、CLI、开发指南与 README 展示图
└── web/                       # Svelte 5 + Tailwind v4 + TypeScript WebGL2 前端
    └── src/
        ├── bridge/            # RPC 客户端与二进制协议解析
        ├── i18n/              # 8 语种模块化字典与系统语言检测
        ├── renderer/          # 纯 TS WebGL2 / 2D 覆盖层 / 断面 / 导览轨渲染内核
        └── ui/                # Svelte 5 组件（工具栏、检查器、示波器、关于弹窗等）
```

---

## 2. 统一版本号机制

全仓库（C++ `tonemap` CLI / Windows `.exe` 文件属性 / MSIX 清单 / 前端关于弹窗 / 打包文件名）共用单一版本源，解析优先级如下：

1. **环境变量 `TONEMAP_VERSION`**（最高优先级，自动去除可选前导 `v`，如 `TONEMAP_VERSION=v1.0.0` → `1.0.0`）；
2. **仓库根目录 [`VERSION`](../VERSION)** 文件（本地开发默认读取）。

---

## 3. 本地开发、测试与打包（Windows）

前置依赖：Visual Studio 2022+（MSVC C++20）、CMake、Ninja、vcpkg、Node.js 22+、Windows SDK（`makepri.exe` / `makeappx.exe`，打包 MSIX 时使用）。**无需预先安装 LunarG Vulkan SDK**：`vulkan-headers`、`volk`、`glslang`、`vkfft` 均由 vcpkg 自动拉取静态构建，运行期动态探测 `vulkan-1.dll`（可通过 `-DTONEMAP_ENABLE_VULKAN=OFF` 在构建期关闭）。

```powershell
# 1. 安装 C++ 静态依赖（首次执行，或更新 vcpkg.json 后）
vcpkg install --triplet x64-windows-static --overlay-triplets=cmake/ci-triplets --x-install-root=vcpkg_installed

# 2. 类型检查并构建前端（产出 web/dist，供宿主编译期内嵌）
cd web
npm ci
npm test
npm run build
cd ..

# 3. 构建发布版并运行 Catch2 单元测试
cmake --preset release
cmake --build --preset release --parallel
ctest --test-dir build/release --output-on-failure

# 4. 一键打包 Windows 单文件便携版（GUI + CLI）与 Microsoft Store MSIX
#    - 仅打包便携版可加 -SkipMsix
#    - 微软商店身份自动读取 git 忽略的 packaging/msix/msstore.local.json
#    - 可通过 $env:TONEMAP_VERSION 临时覆盖版本号
.\scripts\package-windows.ps1

# 5. 本地开发者模式一键注册/覆盖安装开发版 MSIX（自动注册 tonemap 与 tonemap-gui 到用户 PATH）
.\scripts\install-dev-msix.ps1
```

---

## 4. GitHub Actions CI 工作流

仓库工作流拆分为两套，共享同一套 Release-only vcpkg 二进制缓存，所有 Artifact 统一保留 `1` 天：

- **[`.github/workflows/test.yml`](../.github/workflows/test.yml)**（手动 `workflow_dispatch`）：三平台测试矩阵（`web` 前端类型检查与构建 + Windows / macOS / Linux `Catch2` 单元测试与 CLI 冒烟）；
- **[`.github/workflows/release.yml`](../.github/workflows/release.yml)**（`release: [published]` 或手动 `workflow_dispatch`）：从 Release Tag / 手动输入 / `VERSION` 解析 SemVer，构建并上传公开产物至 GitHub Release：
  - Windows 通过 `-SkipMsix` 产出双便携单文件 EXE（`Tonemap-<ver>-win64-portable.exe` 与 `tonemap-<ver>-win64-cli.exe`）；
  - Linux (`x64`) 产出 `tonemap` CLI 压缩包（`Tonemap-<ver>-linux-x64.tar.gz`）；
  - macOS 不在 Release 中分发未签名二进制（保留于 `test.yml` 验证跨平台编译与单元测试，用户可按需从源码构建）；
  - Microsoft Store `.msix` 不在 CI 中生成，仅在本地通过 `scripts/package-windows.ps1` 结合未跟踪的 `packaging/msix/msstore.local.json` 打包并上传 Partner Center。
