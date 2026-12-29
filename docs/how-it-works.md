# How It Works / 工作原理

Smartisan OS Container runs an Android 17 (LineageOS 24.0) + Smartisan OS 8.5 user-space environment inside an ordinary unrooted Android app (`com.smartisan.container`). There is no hypervisor and no CPU emulation: guest arm64 binaries execute natively on the host CPU.

## Architecture Overview

```text
+-------------------------------------------------------------------+
| Host Android App (com.smartisan.container)                        |
|  - MainActivity: SurfaceView, cutout/foldable layout, controls    |
|  - ContainerService: Foreground service keep-alive + Stop action  |
|  - libsmtbridge.so (JNI): memfd framebuffer blit & touch/key IPC  |
+------------------------------^------------------------------------+
                               | Unix abstract socket + SCM_RIGHTS
+------------------------------v------------------------------------+
| User-space Container Runtime: smtrt (runtime/)                    |
|  - User-space ELF loader + guest /system/bin/linker64             |
|  - Seccomp-BPF (SECCOMP_RET_TRAP) + SIGSYS syscall interposition  |
|  - Symlink-aware virtual rootfs (vfs.cc) + SELinux/proc stubs     |
|  - Shared-memory Binder driver (binder.cc: binder/hwbinder/vnd)   |
|  - Virtual /dev/__properties__ (props.cc) + Netlink (netlink.cc)  |
|  - Lean container init (init.cc) + physical PSS/proc watchdog     |
+------------------------------^------------------------------------+
                               | Guest Binder / memfd
+------------------------------v------------------------------------+
| Virtual HALs (hal/) & Guest Android 17 User Space                 |
|  - smt-hald: Gralloc/Allocator, Composer3, software KeyMint,      |
|              lean Vold & Netd stubs                               |
|  - SwiftShader software Vulkan (vulkan.pastel.so)                 |
|  - servicemanager -> SurfaceFlinger -> Zygote -> SystemServer ->  |
|    Smartisan OS Launcher & system apps                            |
+-------------------------------------------------------------------+
```

## Key Components

### 1. `runtime/` (`smtrt`)
- **User-space ELF loader (`loader.cc`)**: Maps guest `ET_EXEC`/`ET_DYN` binaries and `/system/bin/linker64`, sets up Linux `auxv` and stack, and maps executable segments anonymously (`RW` + `pread64` + `mprotect(RX)`) to stay compatible with Android 10+ `untrusted_app` W^X / SELinux policies on `app_data_file`.
- **Seccomp-BPF + `SIGSYS` (`seccomp.cc`, `sys.cc`, `raw_syscall.S`)**: Uses an instruction-pointer whitelist (`smtrt_raw_syscall`) so the `SIGSYS` handler can invoke host syscalls without recursive trapping. High-frequency safe syscalls (`futex`, `clock_gettime`, `read`, `write`, `CLONE_THREAD`, etc.) bypass the trap completely.
- **Virtual rootfs (`vfs.cc`)**: Translates guest absolute paths into the app's private rootfs directory, resolves absolute guest symlinks (such as `/system/bin/linker64 -> /apex/com.android.runtime/bin/linker64`) inside the rootfs, and virtualizes `/sys/fs/selinux`, `/dev/ashmem`, `/dev/kmsg`, and `/dev/socket/*` (via abstract Unix sockets).
- **User-space Binder (`binder.cc`, `arena.cc`)**: Implements `/dev/binder`, `/dev/hwbinder`, and `/dev/vndbinder` in shared memory backed by a futex mutex with dead-owner recovery, FIFO one-way transaction ordering, and Unix-socket `SCM_RIGHTS` file descriptor relay.
- **Lean Init & Watchdog (`init.cc`, `props.cc`)**: Boots a trimmed Android 17 daemon set to stay comfortably under Android 12+'s 32-process Phantom Process Killer limit, tracks physical PSS via `smaps_rollup`, and cascades clean teardown via process groups and `PR_SET_PDEATHSIG`.

### 2. `hal/`
- **`smt-hald` (`smt_hald.cc`, `smt_composer3.cc`, `smt_allocator.cc`, `smt_mapper.cc`)**: Implements AIDL Composer3 and Gralloc/Allocator over `memfd` shared buffers, streaming composed RGBA frames to the host app's `DisplayBridge` over an abstract Unix socket.
- **Software KeyMint & Storage/Net stubs (`smt_keymint_service.cpp`, `smt_vold.cc`, `smt_netd.h`)**: Satisfies Android 17 `keystore2`, `system_server`, and package/storage initialization without requiring privileged host hardware HAL access.

### 3. `app/`
- **`MainActivity.java`**: Manages streamed `RandomAccessFile` rootfs unpacking (avoiding large `AssetManager` mmaps), staged startup controls, aspect-ratio-preserving display layout across cutouts and foldables, collapsible host navigation bar, and synced `last_trace.log` breadcrumbs.
- **`ContainerService.java`**: Keeps the container alive in the background while you switch to other host Android apps, and guarantees clean teardown on notification `Stop` or task swipe-away.
- **`DisplayBridge.java` / `bridge.cc`**: Receives `memfd` framebuffers via `SCM_RIGHTS`, blits frames to `ANativeWindow`, and forwards touch and navigation key packets back to the guest compositor.
