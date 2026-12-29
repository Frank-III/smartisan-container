# Building from Source / 自行构建指南

## Prerequisites / 环境要求

- **Host OS:** Linux (`x86_64`)
- **Build tools:** `cmake` (>= 3.22), `ninja`, `python3`, `rsync`, `bash`
- **JDK:** JDK 11 or 17 (`JAVA_HOME`)
- **Android SDK & NDK:**
  - Android SDK Platform 35 (`android-35`) & Build-Tools `35.0.0` (`ANDROID_HOME`)
  - Android NDK r27 (`27.2.12479018`, `ANDROID_NDK_ROOT`)
- **Guest system tree (only for HAL & full APK packaging):**
  - A locally built Android 17 / LineageOS 24.0 `arm64` GSI product output (`ARM64_GSI`) and source tree (`LINEAGE_DIR`) for AIDL headers and SwiftShader build definitions.
  - Note: This repository does **not** distribute proprietary Smartisan OS firmware or APKs.

---

## 1. Build `smtrt` Container Runtime Only

You can build the standalone C++20 user-space runtime for Linux `x86_64`, Android `x86_64`, and Android `arm64-v8a` without a full LineageOS checkout:

```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_ROOT="$ANDROID_HOME/ndk/27.2.12479018"

./scripts/build-runtime.sh
```

Outputs:
- `build/linux-x86_64/smtrt`
- `build/android-x86_64/smtrt`
- `build/android-arm64-v8a/smtrt`

### Running Runtime Unit Tests (Linux)

```bash
cmake -S runtime -B build/linux-x86_64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux-x86_64
```

Unit test sources are located under `runtime/tests/` (covering Binder refcounting/security contexts, loader checks, virtual permissions, process guards, and virtual Netlink).

---

## 2. Build Virtual HALs & SwiftShader Vulkan (`arm64-v8a`)

```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_ROOT="$ANDROID_HOME/ndk/27.2.12479018"
export LINEAGE_DIR=/path/to/lineage-24
export ARM64_GSI=/path/to/out/target/product/generic_arm64

ABI=arm64-v8a bash hal/build-hal.sh
python3 hal/build-swiftshader-arm64.py
```

`hal/build-hal.sh` automatically regenerates temporary NDK AIDL C++ bindings in `hal/aidl_gen/` (gitignored).

---

## 3. Build & Sign the Container APK

```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_ROOT="$ANDROID_HOME/ndk/27.2.12479018"
export JAVA_HOME=/path/to/jdk-17
export LINEAGE_DIR=/path/to/lineage-24
export ARM64_GSI=/path/to/out/target/product/generic_arm64

# Optional: supply your own signing keystore (defaults to a local ephemeral debug.keystore under build/)
# export KEYSTORE=/path/to/release.keystore
# export KEYSTORE_PASS=...
# export KEY_PASS=...
# export KEY_ALIAS=...

./scripts/build-apk.sh
```

The signed APK and its `SHA-256` digest are written to `build/SmartisanContainer-v<versionCode>.apk`.
