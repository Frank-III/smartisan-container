#!/usr/bin/env bash
# Build the REAL ARM64 Smartisan OS unrooted container APK (com.smartisan.container).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK directory}"
NDK="${ANDROID_NDK_ROOT:-$SDK/ndk/27.2.12479018}"
BT="${ANDROID_BUILD_TOOLS:-$SDK/build-tools/35.0.0}"
PLATFORM="${ANDROID_PLATFORM_JAR:-$SDK/platforms/android-35/android.jar}"
JAVA_HOME="${JAVA_HOME:?Set JAVA_HOME to your JDK 11+ directory}"
JAVAC="$JAVA_HOME/bin/javac"
KEYTOOL="$JAVA_HOME/bin/keytool"
JOBS="${JOBS:-6}"

export ANDROID_HOME="$SDK"
export ANDROID_NDK_ROOT="$NDK"
export JOBS

echo "=== [1/6] Building smtrt runtime (arm64-v8a) ==="
nice -n 19 "$ROOT/scripts/build-runtime.sh"

echo "=== [2/6] Building ARM64 guest HALs (smt-hald, mapper.smt.so, keymint-service) ==="
if [ "${SKIP_HAL:-0}" != "1" ]; then
    ABI=arm64-v8a nice -n 19 bash "$ROOT/hal/build-hal.sh"
fi

echo "=== [3/6] Verifying ARM64 SwiftShader Vulkan HAL (vulkan.pastel.so) ==="
if [ ! -f "$ROOT/build/hal-arm64-v8a/vulkan.pastel.so" ]; then
    python3 "$ROOT/hal/build-swiftshader-arm64.py"
fi

echo "=== [4/6] Building libsmtbridge.so JNI (arm64-v8a) ==="
cmake -S "$ROOT/app/src/main/cpp" -B "$ROOT/build/bridge-android-arm64-v8a" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 -DCMAKE_BUILD_TYPE=Release
nice -n 19 cmake --build "$ROOT/build/bridge-android-arm64-v8a" -j "$JOBS"

echo "=== [5/6] Staging & packing REAL ARM64 Android 17 + Smartisan OS rootfs ==="
ROOTFS_TAR="$ROOT/build/rootfs-arm64.tar.gz"
if [ ! -f "$ROOTFS_TAR" ] || [ "${REPACK_ROOTFS:-1}" = "1" ]; then
    "$ROOT/scripts/pack-rootfs.sh" "$ROOT/build/hal-arm64-v8a" "$ROOTFS_TAR"
fi

echo "=== [6/6] Compiling resources + Java + DEX & signing SmartisanOS-arm64.apk ==="
APK_WORK="$ROOT/build/apk-work"
rm -rf "$APK_WORK"
mkdir -p "$APK_WORK"/{res-flat,classes,dex,assets,lib/arm64-v8a}

# Compile adaptive container icon resources
"$BT/aapt2" compile --dir "$ROOT/app/src/main/res" -o "$APK_WORK/res-flat/res.zip"

"$JAVAC" --release 11 -classpath "$PLATFORM" -d "$APK_WORK/classes" \
    "$ROOT/app/src/main/java/com/smartisan/container/ContainerService.java" \
    "$ROOT/app/src/main/java/com/smartisan/container/DisplayBridge.java" \
    "$ROOT/app/src/main/java/com/smartisan/container/MainActivity.java"

"$BT/d8" --min-api 31 --lib "$PLATFORM" --output "$APK_WORK/dex" \
    "$APK_WORK"/classes/com/smartisan/container/*.class

cp "$ROOT/build/android-arm64-v8a/smtrt" "$APK_WORK/lib/arm64-v8a/libsmtrt.so"
cp "$ROOT/build/bridge-android-arm64-v8a/libsmtbridge.so" "$APK_WORK/lib/arm64-v8a/libsmtbridge.so"
# Build tiny ET_DYN/static ARM64 probe guest ELFs + split L1/L2/L3a/L3b/L3c isolation ladder binaries (all 16 KB aligned)!
CC_ARM64="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android31-clang"
"$CC_ARM64" -nostdlib -shared -Wl,-e,_start -Wl,--build-id=none -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtprobe.so" "$ROOT/runtime/src/probe_guest.S"
"$CC_ARM64" -static -O2 -DPROBE_TAG='"L1_STATIC_LIBC_OK"' -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtl1.so" "$ROOT/runtime/src/probe_libc.c"
"$CC_ARM64" -nostdlib -pie -Wl,--dynamic-linker=/system/bin/linker64 -Wl,-e,_start -Wl,--build-id=none -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtl2.so" "$ROOT/runtime/src/probe_l2_linker.S"
"$CC_ARM64" -static -O2 -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtl3a.so" "$ROOT/runtime/src/probe_l3a_noreserve.c"
"$CC_ARM64" -static -O2 -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtl3b.so" "$ROOT/runtime/src/probe_l3b_file_exec.c"
"$CC_ARM64" -fPIE -pie -O2 -DPROBE_TAG='"L3C_DYN_HELLO_OK"' -Wl,-z,max-page-size=16384 \
    -o "$APK_WORK/lib/arm64-v8a/libsmtl3c.so" "$ROOT/runtime/src/probe_libc.c"
cp "$APK_WORK/lib/arm64-v8a/libsmtprobe.so" "$APK_WORK/lib/arm64-v8a/libsmtl1.so" \
   "$APK_WORK/lib/arm64-v8a/libsmtl2.so" "$APK_WORK/lib/arm64-v8a/libsmtl3a.so" \
   "$APK_WORK/lib/arm64-v8a/libsmtl3b.so" "$APK_WORK/lib/arm64-v8a/libsmtl3c.so" \
   "$ROOT/build/android-arm64-v8a/"
ln -sfn "$ROOTFS_TAR" "$APK_WORK/assets/rootfs.tar.gz"

# Link resources + manifest (keep assets/rootfs.tar.gz uncompressed with -0 .gz)
"$BT/aapt2" link \
    -o "$APK_WORK/linked.apk" \
    -I "$PLATFORM" \
    --manifest "$ROOT/app/src/main/AndroidManifest.xml" \
    "$APK_WORK/res-flat/res.zip" \
    --min-sdk-version 31 \
    --target-sdk-version 35

# Assemble final APK with classes.dex + uncompressed lib/arm64-v8a/*.so + uncompressed assets/rootfs.tar.gz
# (streaming copy to handle large rootfs.tar.gz with low RAM!)
python3 - "$APK_WORK/linked.apk" "$APK_WORK/unaligned.apk" "$APK_WORK/dex/classes.dex" "$APK_WORK/lib" "$ROOTFS_TAR" <<'PY'
import os, sys, zipfile

linked_apk, out_apk, dex_path, lib_dir, rootfs_tar = sys.argv[1:6]
with zipfile.ZipFile(linked_apk, "r") as zin, zipfile.ZipFile(out_apk, "w", allowZip64=True) as zout:
    for item in zin.infolist():
        if item.filename in ("classes.dex", "assets/rootfs.tar.gz"):
            continue
        zout.writestr(item, zin.read(item.filename))
    zout.write(dex_path, "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    for root, _, files in os.walk(lib_dir):
        for fn in sorted(files):
            full = os.path.join(root, fn)
            arc = "lib/" + os.path.relpath(full, lib_dir)
            zout.write(full, arc, compress_type=zipfile.ZIP_STORED)
    zout.write(rootfs_tar, "assets/rootfs.tar.gz", compress_type=zipfile.ZIP_STORED)
PY

"$BT/zipalign" -f -p 4 "$APK_WORK/unaligned.apk" "$APK_WORK/aligned.apk"

KEYSTORE="${KEYSTORE:-$ROOT/build/debug.keystore}"
KEYSTORE_PASS="${KEYSTORE_PASS:-android}"
KEY_PASS="${KEY_PASS:-android}"
KEY_ALIAS="${KEY_ALIAS:-androiddebugkey}"
if [ ! -f "$KEYSTORE" ]; then
    "$KEYTOOL" -genkeypair -v -keystore "$KEYSTORE" -storepass "$KEYSTORE_PASS" -keypass "$KEY_PASS" \
        -alias "$KEY_ALIAS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=SmartisanContainer,O=SmartisanOS,C=US" >/dev/null 2>&1
fi

VER_CODE="$(sed -n 's/.*android:versionCode="\([0-9]*\)".*/\1/p' "$ROOT/app/src/main/AndroidManifest.xml" | head -n1)"
OUT_APK="${OUT_APK:-$ROOT/build/SmartisanContainer-v${VER_CODE:-dev}.apk}"
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass "pass:$KEYSTORE_PASS" --key-pass "pass:$KEY_PASS" \
    --out "$OUT_APK" "$APK_WORK/aligned.apk"

"$BT/apksigner" verify --verbose "$OUT_APK" | head -n 6
sha256sum "$OUT_APK"
ls -lh "$OUT_APK"
