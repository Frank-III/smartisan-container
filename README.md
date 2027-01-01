<h1 align="center">Smartisan OS Container</h1>

<p align="center">
  在未解锁、免 Root 的普通 Android 手机上，以普通应用方式原生运行 Smartisan OS 8.5（Android 17 容器）。<br>
  无需解锁 Bootloader，无需刷机，无需 Root，无需虚拟机。
</p>

<p align="center">
  <a href="https://smartisan.pantaos.dev">官方网站</a> ·
  <a href="https://github.com/Frank-III/smartisan-ios">iOS 原生版 (iPhone / Duo)</a> ·
  <a href="#开始使用">开始使用</a> ·
  <a href="#机型兼容性">机型兼容性</a> ·
  <a href="#尚未支持与已知限制">尚未支持</a> ·
  <a href="#工作原理">工作原理</a> ·
  <a href="docs/building.md">自行构建</a> ·
  <a href="README_EN.md">English</a>
</p>

---

Smartisan OS Container 在你的 Android 手机上通过用户态容器运行时（`smtrt`）直接启动一套基于 Android 17（LineageOS 24.0）移植的 Smartisan OS 8.5 系统。容器内的所有进程直接运行在手机的 ARM64 CPU 上，没有 CPU 模拟，也没有虚拟机；原本需要内核权限或独立系统分区的路径、Binder、属性服务与显示/输入桥接，由开源的用户态运行时与虚拟 HAL 接管。

> **仍在早期开发中。** 当前版本以验证真机可用性与收集机型兼容性为主，部分硬件功能和系统特性仍在补齐中。本仓库**仅包含开源的容器应用、用户态运行时、虚拟 HAL 与构建脚本**，不包含任何 Smartisan OS 专有固件、APK 或系统资产。

## 界面预览

> 本开源仓库仅存放原创代码与文档，不包含 Smartisan 专有图标、图片或未获明确确认的专有系统界面截图。

## 功能特点

- **普通应用，免 Root、免刷机。** 不修改宿主 Android 系统分区，卸载应用即可彻底移除容器与数据。
- **ARM64 原生执行，无虚拟机开销。** 客户系统 ELF 可执行文件与动态链接器直接在手机 CPU 上运行。
- **屏幕自适应与刘海/挖孔避让。** 自动按宿主屏幕比例和 DPI 映射分辨率，支持直板机、全面屏挖孔及折叠屏内/外屏比例居中防拉伸。
- **独立控制栏与后台保活。** 提供可折叠的底部控制栏（返回 / 主页 / 多任务 / 停止 / 隐藏），并通过前台服务在切换宿主应用时保持容器运行，可在通知栏随时一键停止。
- **流式零内存映射解包。** 使用 `RandomAccessFile` 顺序流式解包容器 rootfs，避免大包触发 `AssetManager` 巨量内存映射，并在落盘后做完整性校验。
- **轻量进程与内存守护。** 精简启动链路并内置基于真实 PSS 的内存看门狗与进程上限控制，适配 Android 12+ 的 Phantom Process（幻影进程）限制。
- **分阶段启动与可追踪日志。** 内置分阶段启动按钮（Unpack / 运行时 / 核心服务 / SurfaceFlinger / 完整系统）与同步诊断日志 `last_trace.log`，便于在不同机型上快速定位启动阶段问题。

## 机型兼容性

| 机型 | 芯片 / SoC | 宿主系统 | 当前状态 | 备注 |
| --- | --- | --- | --- | --- |
| **nubia M153（豆包手机）** | Snapdragon 8 Elite | Android 15 | 🧪 早期测试中，暂不适合日常使用 | 正在真机验证稳定性与交互 |
| **OPPO Find N6** | Snapdragon 8 Elite | Android 15 / ColorOS | 🧪 适配测试中 | 折叠屏内/外屏比例自适应已加入 |
| **其他 ARM64 Android 手机** | ARM64 (`arm64-v8a`) | Android 12+ | 📋 欢迎提交测试报告 | 请通过[机型报告模板](https://github.com/Frank-III/smartisan-container/issues/new?template=device_report.yml)反馈 |

### 运行要求

- **架构**：64 位 ARM（`arm64-v8a`）
- **系统版本**：Android 12（API 31）及以上
- **运行内存**：建议 **8 GB 及以上**（6 GB 为最低尝试门槛，系统内存紧张时宿主可能回收容器进程）
- **可用存储**：至少预留 **4 GB** 可用空间用于解包容器系统与数据
- **后台与进程限制**：Android 12/13+ 建议在开发者选项中关闭「停用子进程限制（Disable child process restrictions）」，并将本应用的电池策略设为「无限制」

## 尚未支持与已知限制

以下功能目前尚未实现或存在已知限制，提交问题前请先查阅：

- **GPU 硬件加速。** 当前容器使用内置的 SwiftShader 软件 Vulkan 渲染，在动画帧率、复杂页面渲染和发热量上不及原生 GPU 透传；Adreno / Mali 硬件加速驱动适配在后续计划中。
- **蜂窝通话、短信与基带功能。** 容器内没有独立蜂窝基带，无法拨打电话或收发短信。
- **蓝牙、NFC、GPS 定位、指纹识别与运动传感器。** 暂未桥接至容器内。
- **相机、麦克风与完整音频透传。** 当前以显示、触摸、按键与桌面交互为核心，多媒体外设桥接仍在开发中。
- **Smartisan 原厂云服务与商店。** 欢喜云、原厂账号同步、锤子应用商店等依赖原厂服务端或真机证书的功能不可用。
- **休眠闹钟与系统内 OTA 更新。** 容器无法唤醒休眠中的宿主 Android，也不支持在容器内直接升级系统。
- **同时运行多个容器。** 当前每次仅支持运行一个容器实例。
- **宿主边缘手势冲突。** 宿主 Android 的侧滑返回/底部上滑手势可能与容器内操作重叠，可使用底部内置控制栏（`Back / Home / Recents`），需要全屏时可点击 `Hide ▾` 折叠。

## 工作原理

容器由三部分开源组件协同工作（详见 [docs/how-it-works.md](docs/how-it-works.md)）：

1. **用户态容器运行时 `smtrt`（`runtime/`）**
   - **用户态 ELF 加载器**：直接映射客户 Android 17 二进制与 `/system/bin/linker64`，构造完整 Linux `auxv` 与初始栈，并兼容 Android 10+ 的 `app_data_file` 执行限制。
   - **Seccomp-BPF + `SIGSYS` 系统调用拦截**：仅拦截需要虚拟化的系统调用（路径重定向、虚拟 UID/GID、Binder `ioctl`、Socket、`execve` 等），其余高频安全系统调用直接由宿主内核原生执行。
   - **符号链接感知的虚拟 Rootfs（`vfs.cc`）**：将容器 `/` 映射到应用私有目录，在容器内正确解析绝对路径符号链接（如 `/system/bin/linker64 -> /apex/com.android.runtime/bin/linker64`），并虚拟化 `/sys/fs/selinux` 与 `/proc/self/attr/*`。
   - **用户态 Binder 驱动（`binder.cc`）**：基于共享内存与 `futex` 实现 `/dev/binder`、`/dev/hwbinder`、`/dev/vndbinder`，通过 Unix Socket `SCM_RIGHTS` 中继文件描述符。
   - **精简容器 Init（`init.cc`）与系统属性服务（`props.cc`）**：初始化 `/dev/__properties__`，按阶段拉起最小核心服务集与内存/进程看门狗。
2. **虚拟 HAL 层（`hal/`）**
   - 实现基于 `memfd` 的虚拟 Gralloc/Allocator、Composer3、软件 KeyMint 与精简 Vold/Netd 接口，将客户 `SurfaceFlinger` 合成的帧缓冲推送至宿主应用。
3. **宿主 Android 应用（`app/`）**
   - 通过 JNI 显示桥（`libsmtbridge.so`）接收帧缓冲并绘制到 `SurfaceView`，回传触摸与导航键事件，同时以前台服务管理容器生命周期与同步诊断日志。

## 开始使用

> **分发边界说明：** 本仓库**不分发**包含任何专有系统文件的 APK 或 rootfs 镜像。公开版本仅提供开源容器运行时与宿主构建源码，容器内的客户系统镜像需由用户自行合法构建或提供。

1. 按 [docs/building.md](docs/building.md) 从源码构建开源宿主应用与运行时（如后续在 [GitHub Releases](https://github.com/Frank-III/smartisan-container/releases) 发布仅含开源代码的 Lite 宿主 APK，请先核验 `SHA-256` 校验码）。
2. 打开应用，按需在系统设置中授予通知权限并关闭电池优化；如设备为 Android 12/13+ 且存在子进程数量限制，建议在开发者选项中开启「停用子进程限制」。
3. 准备你自行构建的容器 rootfs 后点击 **`0: Unpack Rootfs Only`** 完成流式解包（需保证至少 3.5 GB 可用空间）。
4. 解包完成后点击 **`3: +Zygote & OS`** 启动容器；如需结束容器，可点击底部 **`Stop`** 或在通知栏点击 **`Stop`**。

## 自行构建

本仓库提供完整的 CMake / NDK / Shell 构建脚本，无需修改宿主系统，详细环境要求与步骤请参阅 [docs/building.md](docs/building.md)。

```bash
# 1. 构建用户态运行时 smtrt（Linux x86_64 + Android x86_64 / arm64-v8a）
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_ROOT=$ANDROID_HOME/ndk/27.2.12479018
./scripts/build-runtime.sh

# 2. 构建宿主 APK（需自备符合要求的 Android 17 arm64 容器 rootfs 源目录）
export JAVA_HOME=/path/to/jdk-17
export LINEAGE_DIR=/path/to/lineage-24
export ARM64_GSI=/path/to/generic_arm64
./scripts/build-apk.sh
```

## 参与项目

- **反馈故障 / 崩溃**：请使用 [Bug Report 模板](https://github.com/Frank-III/smartisan-container/issues/new?template=bug_report.yml)，并尽量附上 `last_trace.log` 或关键 `logcat`。
- **提交机型测试结果**：无论能否跑通，都欢迎使用 [机型兼容性报告模板](https://github.com/Frank-III/smartisan-container/issues/new?template=device_report.yml) 分享你的机型数据。
- **功能建议**：请使用 [Feature Request 模板](https://github.com/Frank-III/smartisan-container/issues/new?template=feature_request.yml)。
- **使用交流**：请前往 [Discussions](https://github.com/Frank-III/smartisan-container/discussions)。
- **代码贡献**：请先阅读 [CONTRIBUTING.md](CONTRIBUTING.md)。
- **安全漏洞**：请勿提交公开 Issue，请参阅 [SECURITY.md](SECURITY.md) 私下报告。

## 权利声明与免责

本项目为独立的开源技术研究项目，与锤子科技（Smartisan）、字节跳动、Google 或 LineageOS 没有任何隶属或背书关系。

- **Smartisan OS** 及相关产品名称、图标与系统组件商标归其各自权利人所有；**Android** 是 Google LLC 的商标。
- **本仓库不包含任何 Smartisan OS 专有固件、专有 APK、rootfs 镜像、专有图标/图片、反编译代码、签名密钥或设备专有二进制文件。** 任何专有系统文件均需由用户自行合法获取或构建。
- 本软件按「原样」提供，不附带任何明示或暗示的担保。

## 许可证

本项目代码采用 [Apache-2.0](LICENSE) 许可证开源。第三方开源组件适用其各自许可证。

## 致谢

本项目的免 Root 容器架构受到以下优秀开源项目的启发，特此致谢：

- [tiann/iDroid](https://github.com/tiann/iDroid)
- [NarYuki/Droidmony](https://github.com/NarYuki/Droidmony)
- [twoyi/twoyi](https://github.com/twoyi/twoyi)
- [LineageOS](https://lineageos.org/) 与 [SwiftShader](https://swiftshader.googlesource.com/SwiftShader)
