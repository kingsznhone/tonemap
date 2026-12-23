# Contributing to Tonemap

[中文说明](#贡献指南中文)

Thank you for your interest in contributing to **Tonemap**! Bug reports, feature discussions, documentation fixes, and pull requests are all welcome.

---

## Contributor License Agreement (CLA)

Tonemap's public source code is released under **GPL-3.0-only** ([LICENSE](./LICENSE)), while official store builds (such as Microsoft Store and future Apple App Store releases) may be distributed under separate commercial or store-standard licenses.

By submitting a Pull Request, patch, or other contribution to this repository, you agree to the following terms:

1. **You retain copyright** to your contributions.
2. **Broad license grant for dual-licensing & store distribution**: You grant the project maintainer(s) a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable copyright and patent license to reproduce, prepare derivative works of, publicly display, publicly perform, sublicense, and distribute your contributions and such derivative works under:
   - the repository's open-source license (**GPL-3.0-only** or any future open-source license chosen by the maintainer), **and**
   - **commercial, proprietary, or app store licenses** (including Microsoft Store, Apple App Store, and other official distribution channels).
3. **Originality & third-party code**: You represent that your contribution is your original work (or that you have sufficient rights to submit it under these terms) and does not introduce undisclosed third-party GPL/LGPL or otherwise incompatible code without prior approval from the maintainer.

If you do not agree to these terms, please do not submit a Pull Request.

---

## Before Submitting a PR

- Read the [Development, Build & Packaging Guide](./docs/development.md) and [Coding Standards](./docs/coding-standards.md).
- Keep pull requests focused on a single bug fix or feature.
- Run local checks before opening a PR:
  - **Web (`web/`)**: `npm run lint`, `npm run check`, `npm run format:check`, `npm test`
  - **Core C++**: build and run `tonemap_core_tests`
- Do not introduce new GPL/LGPL third-party dependencies into shared core modules without discussing it in an issue first.

---

## 贡献指南（中文）

感谢你对 **Tonemap** 的关注！欢迎提交 Issue、文档改进与 Pull Request。

### 贡献者许可协议（CLA）

Tonemap 的公开源码基于 **GPL-3.0-only** 开源（见 [LICENSE](./LICENSE)），同时项目维护者保留在官方应用商店与商业渠道（如 Microsoft Store 及未来的 Apple App Store）以独立商业 / 商店协议进行二次分发的权利。

向本仓库提交 Pull Request、补丁或其他贡献，即表示你同意以下条款：

1. **保留著作权**：你保留自己所提交贡献的原始著作权。
2. **双授权与商店渠道分发许可**：你向项目维护者授予一项永久的、全球性的、非排他的、免费的、不可撤销的著作权与专利许可，允许维护者对你的贡献及其衍生作品进行复制、修改、再许可及分发，包括但不限于：
   - 按照本仓库的开源协议（**GPL-3.0-only** 或维护者未来选定的其他开源协议）分发；
   - 按照**商业协议、闭源协议或官方应用商店标准协议**（包括 Microsoft Store、Apple App Store 及其他官方分发渠道）进行二次分发。
3. **原创性与第三方代码声明**：你确认提交的内容为本人原创（或你已获得足够授权以按上述条款提交），且未经维护者事先同意，不包含未声明的第三方 GPL / LGPL 或其他不兼容协议的代码。

如不同意上述条款，请勿提交 Pull Request。

### 提交 PR 前请确认

- 已阅读 [开发、构建与打包指南](./docs/development.md) 与 [编码规范](./docs/coding-standards.md)。
- 每个 PR 尽量聚焦单一问题或功能。
- 提交前已通过本地校验：
  - **前端（`web/`）**：`npm run lint`、`npm run check`、`npm run format:check`、`npm test`
  - **核心 C++**：编译并通过 `tonemap_core_tests`
- 请勿在未提前通过 Issue 讨论的情况下，向核心共享模块引入新的 GPL / LGPL 第三方依赖。
