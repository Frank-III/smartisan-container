<!-- GitHub Release 说明模板（参考 Droidmony / iDroid 双语发布格式） -->
<!-- 使用时请替换版本号、变更项、已知问题、提交哈希与实际 SHA-256 值 -->

## 简体中文

> 一句话概括本次更新的核心亮点（例如：提升启动稳定性、适配折叠屏比例、修复某类机型显示或触摸问题）。

### 更新前须知
- **覆盖安装说明**：本版本是否可直接覆盖安装上一版本，或是否需要重新解包 rootfs（请明确说明，避免用户丢失数据）。
- **首次启动提示**：更新后首次启动可能需要 1～2 分钟完成流式解包或缓存重建。

### 新增内容
- **特性名称**（#编号）：简明描述用户可感知的变化。

### 问题修复
- **问题描述**（#编号）：说明修复了什么现象，以及在哪些机型上已验证。

### 已知问题
- 当前使用 SwiftShader 软件 Vulkan 渲染，流畅度与发热量不及原生 GPU 透传。
- 暂不支持蜂窝通话/短信、蓝牙、NFC、GPS、指纹、相机、麦克风与原厂云服务。
- 宿主 Android 的边缘手势可能与容器操作冲突，可使用底部内置控制栏并在需要全屏时点击 `Hide ▾` 折叠。
- 反馈问题前请先查阅 [README.md](README.md#尚未支持与已知限制)，并在 [Bug Report](https://github.com/Frank-III/smartisan-container/issues/new?template=bug_report.yml) 中附上 `last_trace.log` 或 `logcat`。

---

## English

> One-sentence summary of the main highlights in this release.

### Before updating
- **Upgrade path:** State clearly whether this APK installs cleanly over the previous version or requires re-unpacking the container rootfs.
- **First launch:** Note expected first-boot duration and free-space requirements (>= 3.5 GB).

### New
- **Feature name** (#issue): Short user-facing description.

### Fixed
- **Bug description** (#issue): What was broken and which device(s) verified the fix.

### Known issues
- Graphics currently run via SwiftShader software Vulkan; hardware GPU acceleration is not enabled yet.
- Cellular calls/SMS, Bluetooth, NFC, GPS, fingerprint, camera, microphone, and vendor cloud services are not supported yet.
- Host navigation gestures may overlap with guest edge swipes; use the built-in bottom navigation bar (`Hide ▾` to collapse).
- Please check [README_EN.md](README_EN.md#not-supported-yet) before filing a [Bug Report](https://github.com/Frank-III/smartisan-container/issues/new?template=bug_report.yml) and attach `last_trace.log` / `logcat`.

---

## 附件与完整性校验 / Assets & Verification

> **发布红线 / Release rule:** 仅允许附加纯开源构建产物（如不含专有 rootfs 的源码包或 Lite 宿主包）与 `SHA256SUMS`。**严禁**在公开 Release 附加包含任何 Smartisan 专有系统文件的 APK 或 rootfs 镜像。

| File | Description | SHA-256 |
| --- | --- | --- |
| `smartisan-container-vX.Y.Z-src.tar.gz` | Open-source runtime/app source archive (no proprietary files) | `<paste-sha256-here>` |
| `SHA256SUMS` | Checksum manifest | — |

```bash
# Verify file checksum
sha256sum -c SHA256SUMS
```

### 说明 / Notes
- Built from commit `<commit-sha>`.
- Contains only our open-source container runtime, virtual HALs, host app, and build scripts — **no APK carrying proprietary system files, no rootfs, no proprietary icons/artwork, and no vendor keys**.
- Smartisan OS and related marks belong to their respective owners; Android is a trademark of Google LLC.
