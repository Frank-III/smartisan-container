# 参与贡献 / Contributing

欢迎使用中文或英文提交 Issue、机型报告和 Pull Request。 / Chinese and English are both welcome everywhere.

| 内容 / You have | 提交位置 / Where |
| --- | --- |
| 故障或崩溃 / A bug or crash | [Bug Report](https://github.com/Frank-III/smartisan-container/issues/new?template=bug_report.yml)（请附上日志 / include logs） |
| 机型测试结果 / A device test result | [Device Report](https://github.com/Frank-III/smartisan-container/issues/new?template=device_report.yml) |
| 功能建议 / A feature request | [Feature Request](https://github.com/Frank-III/smartisan-container/issues/new?template=feature_request.yml) |
| 使用疑问 / A question | [Discussions](https://github.com/Frank-III/smartisan-container/discussions) |
| 安全漏洞 / A security vulnerability | [私下报告 / Report privately](SECURITY.md) |

---

## Issue 处理流程 / How issues are triaged

1. **`needs triage`**：新提交的问题，尚未分类。 / Newly opened and not yet reviewed.
2. **`needs info`**：缺少日志、版本号或复现步骤；请按评论提示补充。 / Missing logs, version info, or repro steps; please reply with the requested details.
3. **`confirmed`**：已确认复现或已接受建议。 / Reproduced or accepted.
4. 修复合并后关闭，或因重复（`duplicate`）、暂不计划支持（`wontfix`）及超出容器范围而关闭。

---

## Pull Request 指南 / Pull requests

- **较大改动请先开 Issue 讨论**，避免重复或方向不一致的工作；小修小补可直接提交 PR。 / Open an issue before starting large changes; small fixes are welcome directly.
- **每个 PR 只聚焦一个主题**，并写明修改原因及测试机型（若未在真机测试，如实说明即可）。 / Keep one topic per PR and note which device(s) you tested on (or state "not tested on device").
- **运行时逻辑请附带单元测试**：涉及 `runtime/src/` 的行为变更，请补充或更新 `runtime/tests/` 中的测试并确认构建通过。 / Add or update tests in `runtime/tests/` for runtime changes.
- **不要提交生成文件或本地路径**：`build/`、`hal/aidl_gen/`、APK、rootfs 归档、密钥库和本机绝对路径均不得出现在提交中。 / Never commit build artifacts, `hal/aidl_gen/`, APKs, rootfs archives, keystores, or machine-specific absolute paths.
- 架构说明见 [docs/how-it-works.md](docs/how-it-works.md)，构建步骤见 [docs/building.md](docs/building.md)。

---

## 严禁提交的内容 / What cannot be accepted

为了保持项目合法、干净与可公开维护，以下内容**绝对不会被接受**：

1. **任何 Smartisan OS 专有固件、专有 APK、系统镜像、专有资源文件或反编译源码**（欢迎用文字描述接口行为或兼容问题）。 / Any proprietary Smartisan OS firmware, APKs, system images, assets, or decompiled code (plain-text behavioral descriptions are welcome).
2. **签名密钥、证书或真实设备私钥/序列号**（包括 `*.keystore`、真实设备身份标识等）。 / Signing keys, keystores, certificates, or real device credentials/serials.
3. **来源不明或与本项目许可证（[Apache-2.0](LICENSE)）不兼容的第三方代码**。 / Code with unclear provenance or a license incompatible with [Apache-2.0](LICENSE).
4. **未公开披露的底层系统安全漏洞细节**——如发现安全问题，请走 [SECURITY.md](SECURITY.md) 私密通道。 / Undisclosed security vulnerabilities — always report privately via [SECURITY.md](SECURITY.md).
