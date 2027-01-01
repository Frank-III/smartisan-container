<h1 align="center">Smartisan OS Container</h1>

<p align="center">
  Run Smartisan OS 8.5 (Android 17) as an ordinary app on stock arm64 Android phones.<br>
  No bootloader unlock. No flashing. No root. No virtual machine.
</p>

<p align="center">
  <a href="https://smartisan.pantaos.dev">Website</a> ·
  <a href="https://github.com/Frank-III/smartisan-ios">iOS Native (iPhone / Duo)</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#device-compatibility">Compatibility</a> ·
  <a href="#not-supported-yet">Limitations</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="docs/building.md">Build</a> ·
  <a href="README.md">简体中文</a>
</p>

---

Smartisan OS Container boots an Android 17 (LineageOS 24.0) + Smartisan OS 8.5 environment inside an ordinary Android application using a user-space container runtime (`smtrt`). Guest processes execute directly on the phone's arm64 CPU with no CPU emulation and no hypervisor; path virtualization, Binder IPC, system properties, and display/input bridging are handled in user space.

> **Work in progress.** Expect rough edges and missing hardware features. This repository contains **only the open-source host app, user-space container runtime, virtual HALs, and build scripts** — it contains no proprietary Smartisan OS firmware, APKs, or assets.

## Preview

> This open-source repository contains only our own source code and documentation — no proprietary Smartisan icons, artwork, or uncleared proprietary UI screenshots.

## What it can do

- **Ordinary app, no root or flashing.** Your host Android system and data remain untouched; uninstalling the app removes the container cleanly.
- **Native arm64 execution.** Guest ELF binaries and `/system/bin/linker64` run directly on your phone's CPU with no VM or instruction translation.
- **Adaptive display & cutout handling.** Automatically matches host screen aspect ratio and DPI across tall bar phones, camera cutouts, and foldable cover/inner displays without stretching.
- **Collapsible control bar & background keep-alive.** Includes a collapsible host bar (`Back / Home / Recents / Stop / Hide`) and a foreground service so switching away to other host apps keeps the guest alive, with a one-tap `Stop` action in the notification shade.
- **Streamed zero-mmap rootfs unpacking.** Extracts the container rootfs sequentially via `RandomAccessFile` (avoiding large `AssetManager` memory maps) with integrity verification before committing.
- **Lean process & memory guard.** Boots a trimmed Android 17 daemon set with a physical-PSS watchdog and process cap to stay within Android 12+'s Phantom Process Killer budget.
- **Staged boot & diagnostic tracing.** Built-in staged boot controls and synced `last_trace.log` breadcrumbs make bringing up new devices straightforward.

## Device compatibility

| Device | SoC | Host Android | Status | Notes |
| --- | --- | --- | --- | --- |
| **nubia M153 (Doubao Phone)** | Snapdragon 8 Elite | Android 15 | 🧪 Early test, not for daily use yet | Ongoing on-device verification |
| **OPPO Find N6** | Snapdragon 8 Elite | Android 15 / ColorOS | 🧪 Testing next | Foldable cover/inner aspect-ratio handling included |
| **Other arm64 Android phones** | `arm64-v8a` | Android 12+ | 📋 Reports welcome | Share results via [Device Report](https://github.com/Frank-III/smartisan-container/issues/new?template=device_report.yml) |

### Requirements

- **Architecture:** 64-bit ARM (`arm64-v8a`)
- **Host OS:** Android 12 (API 31) or newer
- **RAM:** **8 GB+ recommended** (6 GB minimum; Android may reclaim the container under memory pressure)
- **Free storage:** At least **4 GB** free for the unpacked container rootfs and data
- **Background & process limits:** On Android 12/13+, disabling child-process restrictions in Developer Options and setting Battery usage to **Unrestricted** is recommended

## Not supported yet

These features are not implemented yet or have known limitations. Please check this list before opening an issue:

- **Hardware GPU acceleration.** Graphics currently run through SwiftShader software Vulkan inside the container; Adreno/Mali hardware acceleration is planned for a future milestone.
- **Cellular calls, SMS, and modem/baseband.** No cellular radio is exposed inside the container.
- **Bluetooth, NFC, GPS location, fingerprint, and motion sensors.** Not bridged yet.
- **Camera, microphone, and full audio passthrough.** Current focus is display, touch, navigation, and core OS stability; audio/camera bridges are still in progress.
- **Proprietary Smartisan cloud services & app store.** Cloud sync, Smartisan accounts, and store downloads requiring vendor certificates or retired servers do not work.
- **Alarms while the host sleeps & in-guest OTA updates.**
- **Multiple containers running simultaneously.** Only one container runs at a time.
- **Host navigation gesture overlap.** Android's system edge gestures can intercept guest swipes; use the built-in bottom bar (`Back / Home / Recents`) and collapse it (`Hide ▾`) whenever you want full-bleed display.

## How it works

The container combines three open-source layers (see [docs/how-it-works.md](docs/how-it-works.md) for details):

1. **User-space container runtime `smtrt` (`runtime/`)**
   - **User-space ELF loader:** Maps guest Android 17 binaries and `/system/bin/linker64`, constructs Linux `auxv`/stack, and handles `app_data_file` W^X execution constraints on stock Android 10+.
   - **Seccomp-BPF + `SIGSYS` syscall interposition:** Traps only virtualized syscalls (paths, UID/GID, Binder `ioctl`, sockets, `execve`) while letting fast safe syscalls run natively in the host kernel.
   - **Symlink-aware virtual rootfs (`vfs.cc`):** Maps `/` to the app's private rootfs directory, resolves absolute guest symlinks inside the container, and stubs `/sys/fs/selinux` and `/proc/self/attr/*`.
   - **User-space Binder driver (`binder.cc`):** Shared-memory `/dev/binder`, `/dev/hwbinder`, and `/dev/vndbinder` with futex synchronization and Unix-socket `SCM_RIGHTS` fd relay.
   - **Lean container init (`init.cc`) & property service (`props.cc`):** Initializes `/dev/__properties__`, boots essential daemons in stages, and monitors total PSS and process counts.
2. **Virtual HALs (`hal/`)**
   - `memfd`-backed Gralloc/Allocator, Composer3, software KeyMint, and lean Vold/Netd stubs streaming `SurfaceFlinger` frames to the host app.
3. **Host Android app (`app/`)**
   - Receives frames over the JNI display bridge (`libsmtbridge.so`) onto a `SurfaceView`, forwards touch/key input, and manages container lifecycle via a foreground service.

## Getting started

> **Distribution boundary:** This repository does **not** distribute any APK or rootfs archive containing proprietary Smartisan system files. Public releases (if/when published) may contain only our open-source container runtime / host app; any guest system image must be built or supplied independently by the user.

1. [Build from source](docs/building.md) (or, if an open-source-only host build is published under [GitHub Releases](https://github.com/Frank-III/smartisan-container/releases), verify its `SHA-256` checksum first).
2. Open the app, grant notification permission if prompted, and set host Battery optimization to **Unrestricted** (and disable child-process restrictions in Developer Options on Android 12/13+ if available).
3. With your own prepared guest rootfs, tap **`0: Unpack Rootfs Only`** first (requires at least 3.5 GB free space).
4. Tap **`3: +Zygote & OS`** to boot. Use the bottom **`Stop`** button or the persistent notification **`Stop`** action to shut down cleanly.

## Building from source

See [docs/building.md](docs/building.md) for prerequisites and full instructions.

```bash
# 1. Build the smtrt runtime (Linux x86_64 + Android x86_64 / arm64-v8a)
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_ROOT=$ANDROID_HOME/ndk/27.2.12479018
./scripts/build-runtime.sh

# 2. Build the host APK (requires your own built Android 17 arm64 guest system tree)
export JAVA_HOME=/path/to/jdk-17
export LINEAGE_DIR=/path/to/lineage-24
export ARM64_GSI=/path/to/generic_arm64
./scripts/build-apk.sh
```

## Taking part

- **Bug reports:** Open a [Bug Report](https://github.com/Frank-III/smartisan-container/issues/new?template=bug_report.yml) with your device info and `last_trace.log` / `logcat`.
- **Device testing:** Share how far it gets on your phone using the [Device Report](https://github.com/Frank-III/smartisan-container/issues/new?template=device_report.yml) form.
- **Feature requests:** Submit a [Feature Request](https://github.com/Frank-III/smartisan-container/issues/new?template=feature_request.yml).
- **Questions & discussion:** Use [Discussions](https://github.com/Frank-III/smartisan-container/discussions).
- **Pull requests:** Read [CONTRIBUTING.md](CONTRIBUTING.md) first.
- **Security issues:** Please report privately via [SECURITY.md](SECURITY.md).

## Legal & disclaimer

Smartisan OS Container is an independent open-source project and is not affiliated with, sponsored by, or endorsed by Smartisan, ByteDance, Google LLC, or LineageOS.

- **Smartisan OS** and related names/trademarks belong to their respective owners. **Android** is a trademark of Google LLC.
- **This repository contains no proprietary Smartisan OS firmware, APKs, rootfs images, proprietary icons/artwork, decompiled code, signing keys, or vendor blobs.** Any proprietary system files must be obtained or built independently by the user.
- This software is provided "as is", without warranty of any kind.

## License

[Apache-2.0](LICENSE). Third-party components remain under their respective licenses.

## Acknowledgements

Inspired by the rootless container architectures of:

- [tiann/iDroid](https://github.com/tiann/iDroid)
- [NarYuki/Droidmony](https://github.com/NarYuki/Droidmony)
- [twoyi/twoyi](https://github.com/twoyi/twoyi)
- [LineageOS](https://lineageos.org/) and [SwiftShader](https://swiftshader.googlesource.com/SwiftShader)
