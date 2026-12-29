#!/usr/bin/env bash
set -euo pipefail

ABI="${ABI:-x86_64}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LINEAGE="${LINEAGE_DIR:?Set LINEAGE_DIR to your AOSP/LineageOS source checkout}"
EMU="${EMU_OUT:-$LINEAGE/out/target/product/emu64x}"
ARM64_GSI="${ARM64_GSI:-$LINEAGE/out/target/product/generic_arm64}"
SDK="${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK directory}"
NDK="${ANDROID_NDK_ROOT:-$SDK/ndk/27.2.12479018}"
AIDL="$LINEAGE/out/host/linux-x86/bin/aidl"

if [ "$ABI" = "arm64-v8a" ]; then
    CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android35-clang++"
    TARGET_TRIPLE="aarch64-linux-android37"
    SYSROOT_LIB="$ARM64_GSI/system/lib64"
    BIONIC_LIB="$ARM64_GSI/apex/com.android.runtime/lib64/bionic"
    OUT_DIR="$ROOT/build/hal-arm64-v8a"
elif [ "$ABI" = "x86_64" ]; then
    CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++"
    TARGET_TRIPLE="x86_64-linux-android37"
    SYSROOT_LIB="$EMU/system/lib64"
    BIONIC_LIB="$EMU/apex/com.android.runtime/lib64/bionic"
    OUT_DIR="$ROOT/build/hal-x86_64"
else
    echo "Unsupported ABI: $ABI (expected x86_64 or arm64-v8a)" >&2
    exit 1
fi

GEN="$ROOT/hal/aidl_gen"
OBJ="$OUT_DIR/obj"
mkdir -p "$GEN/include" "$GEN/src" "$OBJ"

if [ ! -f "$GEN/include/aidl/android/net/IDnsResolver.h" ] || [ "${REGEN_AIDL:-0}" = "1" ]; then
    echo "=== Generating NDK AIDL stubs ==="
    rm -rf "$GEN/include" "$GEN/src" "$OBJ"
    mkdir -p "$GEN/include" "$GEN/src" "$OBJ"
    "$AIDL" --lang=ndk \
        -I "$LINEAGE/system/apex/apexd/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/system/apex/apexd/aidl/android/apex/"*.aidl
    "$AIDL" --lang=ndk \
        -I "$LINEAGE/system/core/storaged/binder" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/system/core/storaged/binder/android/os/IStoraged.aidl"
    "$AIDL" --lang=ndk --structured --version=18 \
        -I "$LINEAGE/packages/modules/Connectivity/staticlibs/netd/binder" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/packages/modules/Connectivity/staticlibs/netd/binder/android/net/"*.aidl \
        "$LINEAGE/packages/modules/Connectivity/staticlibs/netd/binder/android/net/netd/aidl/"*.aidl \
        "$LINEAGE/packages/modules/Connectivity/staticlibs/netd/binder/android/net/metrics/"*.aidl
    "$AIDL" --lang=ndk --structured --version=17 \
        -I "$LINEAGE/packages/modules/DnsResolver/binder" \
        -I "$LINEAGE/packages/modules/Connectivity/staticlibs/netd/binder" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/packages/modules/DnsResolver/binder/android/net/"*.aidl \
        "$LINEAGE/packages/modules/DnsResolver/binder/android/net/resolv/aidl/"*.aidl
    mkdir -p "$GEN/aidl_patched/android/os"
    for f in "$LINEAGE/system/vold/binder/android/os/"*.aidl; do
        sed 's/FileDescriptor fuseFd/in ParcelFileDescriptor fuseFd/g; s/\bFileDescriptor\b/ParcelFileDescriptor/g' "$f" > "$GEN/aidl_patched/android/os/$(basename "$f")"
    done
    "$AIDL" --lang=ndk \
        -I "$LINEAGE/frameworks/native/aidl/binder" \
        -I "$LINEAGE/frameworks/base/core/java" \
        -I "$GEN/aidl_patched" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/frameworks/base/core/java/android/os/incremental/IncrementalFileSystemControlParcel.aidl" \
        "$GEN/aidl_patched/android/os/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf --version=5 \
        -I "$LINEAGE/hardware/interfaces/health/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/health/aidl/android/hardware/health/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/common/fmq/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/common/fmq/aidl/android/hardware/common/fmq/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf --version=7 \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/common/fmq/aidl" \
        -I "$LINEAGE/hardware/interfaces/power/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/power/aidl/android/hardware/power/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf --version=1 \
        -I "$LINEAGE/system/hardware/interfaces/suspend/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/WakeLockType.aidl" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/IWakeLock.aidl" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/ISystemSuspend.aidl"
    "$AIDL" --lang=ndk --structured --version=1 \
        -I "$LINEAGE/system/hardware/interfaces/suspend/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/ISuspendCallback.aidl" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/IWakelockCallback.aidl" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/ISuspendControlService.aidl"
    "$AIDL" --lang=ndk \
        -I "$LINEAGE/system/hardware/interfaces/suspend/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/system/hardware/interfaces/suspend/aidl/android/system/suspend/internal/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/common/aidl/android/hardware/common/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/graphics/common/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/graphics/common/aidl/android/hardware/graphics/common/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf --version=3 \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/graphics/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/graphics/allocator/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/graphics/allocator/aidl/android/hardware/graphics/allocator/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf \
        -I "$LINEAGE/hardware/interfaces/drm/common/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/drm/common/aidl/android/hardware/drm/"*.aidl
    "$AIDL" --lang=ndk --structured --stability=vintf --version=5 \
        -I "$LINEAGE/hardware/interfaces/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/graphics/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/drm/common/aidl" \
        -I "$LINEAGE/hardware/interfaces/graphics/composer/aidl" \
        -h "$GEN/include" -o "$GEN/src" \
        "$LINEAGE/hardware/interfaces/graphics/composer/aidl/android/hardware/graphics/composer3/"*.aidl
fi

CXXFLAGS=(
    -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -fPIC
    --target="$TARGET_TRIPLE"
    -I "$ROOT/hal"
    -I "$GEN/include"
    -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_ndk"
    -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_cpp"
    -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_platform"
    -I "$LINEAGE/hardware/interfaces/graphics/mapper/stable-c/include"
    -I "$LINEAGE/hardware/interfaces/graphics/mapper/stable-c/implutils/include"
    -I "$LINEAGE/system/core/libcutils/include"
    -I "$LINEAGE/system/core/libutils/include"
    -I "$LINEAGE/system/libbase/include"
)

compile_one() {
    local src="$1"
    local rel="${src#$ROOT/}"
    local obj="$OBJ/${rel//\//_}.o"
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
        "$CLANG" "${CXXFLAGS[@]}" -c "$src" -o "$obj"
    fi
}
export -f compile_one
export CLANG ROOT OBJ
export CXXFLAGS_STR="${CXXFLAGS[*]}"

ALL_SRCS=(
    "$ROOT/hal/smt_mapper.cc"
    "$ROOT/hal/smt_hald.cc"
    "$ROOT/hal/smt_allocator.cc"
    "$ROOT/hal/smt_composer3.cc"
    "$ROOT/hal/smt_vold.cc"
    "$GEN/src/android/apex/"*.cpp
    "$GEN/src/android/net/"*.cpp
    "$GEN/src/android/net/metrics/"*.cpp
    "$GEN/src/android/net/netd/aidl/"*.cpp
    "$GEN/src/android/net/resolv/aidl/"*.cpp
    "$GEN/src/android/os/"*.cpp
    "$GEN/src/android/os/incremental/"*.cpp
    "$GEN/src/android/hardware/health/"*.cpp
    "$GEN/src/android/hardware/common/fmq/"*.cpp
    "$GEN/src/android/hardware/power/"*.cpp
    "$GEN/src/android/system/suspend/"*.cpp
    "$GEN/src/android/system/suspend/internal/"*.cpp
    "$GEN/src/android/hardware/common/"*.cpp
    "$GEN/src/android/hardware/graphics/common/"*.cpp
    "$GEN/src/android/hardware/graphics/allocator/"*.cpp
    "$GEN/src/android/hardware/drm/"*.cpp
    "$GEN/src/android/hardware/graphics/composer3/"*.cpp
)

JOBS="${JOBS:-6}"
echo "=== Compiling ${#ALL_SRCS[@]} files for $ABI in parallel ($JOBS jobs, nice 19) ==="
printf '%s\n' "${ALL_SRCS[@]}" | nice -n 19 xargs -P "$JOBS" -I {} bash -c '
    src="$1"
    rel="${src#$ROOT/}"
    obj="$OBJ/${rel//\//_}.o"
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
        "$CLANG" $CXXFLAGS_STR -c "$src" -o "$obj"
    fi
' _ {}

obj_for() {
    local src="$1"
    local rel="${src#$ROOT/}"
    echo "$OBJ/${rel//\//_}.o"
}

echo "=== Linking mapper.smt.so ($ABI) ==="
MAPPER_OBJS=("$(obj_for "$ROOT/hal/smt_mapper.cc")")
for s in "$GEN/src/android/hardware/common/"*.cpp "$GEN/src/android/hardware/graphics/common/"*.cpp; do
    MAPPER_OBJS+=("$(obj_for "$s")")
done
"$CLANG" -shared "${MAPPER_OBJS[@]}" \
    -L "$SYSROOT_LIB" \
    -Wl,-rpath-link,"$SYSROOT_LIB" \
    -Wl,-rpath-link,"$BIONIC_LIB" \
    -Wl,-z,max-page-size=16384 \
    -lbinder_ndk -lcutils -llog -static-libstdc++ \
    -o "$OUT_DIR/mapper.smt.so"

echo "=== Linking smt-hald ($ABI) ==="
HALD_OBJS=()
for s in "${ALL_SRCS[@]}"; do
    if [ "$s" != "$ROOT/hal/smt_mapper.cc" ]; then
        HALD_OBJS+=("$(obj_for "$s")")
    fi
done
"$CLANG" -fPIE -pie "${HALD_OBJS[@]}" \
    -L "$SYSROOT_LIB" \
    -Wl,-rpath-link,"$SYSROOT_LIB" \
    -Wl,-rpath-link,"$BIONIC_LIB" \
    -Wl,-z,max-page-size=16384 \
    -lbinder_ndk -llog -static-libstdc++ \
    -o "$OUT_DIR/smt-hald"

if [ "$ABI" = "arm64-v8a" ]; then
    echo "=== Building android.hardware.security.keymint-service ($ABI) ==="
    KM_SOONG="$LINEAGE/out/soong/.intermediates/hardware/interfaces/security"
    AOSP_CLANG="$LINEAGE/prebuilts/clang/host/linux-x86/clang-r596125/bin/clang++"
    NDK_SYSROOT="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
    "$AOSP_CLANG" --target=aarch64-linux-android35 --sysroot="$NDK_SYSROOT" -fuse-ld=lld \
        -std=c++20 -O2 -fPIC -shared -fno-rtti -fno-exceptions -DSMT_KEYMINT_AS_LIBRARY \
        -nostdinc++ -isystem "$LINEAGE/prebuilts/clang/host/linux-x86/clang-r596125/include/c++/v1" \
        -I "$LINEAGE/system/keymaster/ng/include" \
        -I "$LINEAGE/system/keymaster/include" \
        -I "$LINEAGE/system/libcppbor/include/cppbor" \
        -I "$LINEAGE/hardware/libhardware/include" \
        -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_ndk" \
        -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_cpp" \
        -I "$LINEAGE/frameworks/native/libs/binder/ndk/include_platform" \
        -I "$LINEAGE/system/libbase/include" \
        -I "$LINEAGE/system/core/libcutils/include" \
        -I "$LINEAGE/system/core/libutils/include" \
        -I "$KM_SOONG/keymint/aidl/android.hardware.security.keymint-V5-ndk-source/gen/include" \
        -I "$KM_SOONG/rkp/aidl/android.hardware.security.rkp-V3-ndk-source/gen/include" \
        -I "$KM_SOONG/secureclock/aidl/android.hardware.security.secureclock-V1-ndk-source/gen/include" \
        -I "$KM_SOONG/sharedsecret/aidl/android.hardware.security.sharedsecret-V1-ndk-source/gen/include" \
        "$ROOT/hal/smt_keymint_service.cpp" \
        -L "$SYSROOT_LIB" \
        -Wl,-z,max-page-size=16384 \
        -Wl,-rpath-link,"$SYSROOT_LIB" \
        -Wl,-rpath-link,"$BIONIC_LIB" \
        -nostdlib++ -lc++ \
        -lkeymint_fake_latest \
        -l:android.hardware.security.keymint-V5-ndk.so \
        -l:android.hardware.security.rkp-V3-ndk.so \
        -l:android.hardware.security.secureclock-V1-ndk.so \
        -l:android.hardware.security.sharedsecret-V1-ndk.so \
        -lpuresoftkeymasterdevice -lkeymaster_portable -lbase -lbinder_ndk -llog \
        -o "$OUT_DIR/libsmt_keymint.so"
    ls -lh "$OUT_DIR/smt-hald" "$OUT_DIR/mapper.smt.so" "$OUT_DIR/libsmt_keymint.so" "$OUT_DIR/android.hardware.security.keymint-service"
    exit 0
fi

echo "=== Installing into test-rootfs ==="
RF="$ROOT/build/test-rootfs"
mkdir -p "$RF/vendor/bin/hw" "$RF/vendor/lib64/hw" "$RF/vendor/etc/vintf/manifest"
cp "$OUT_DIR/smt-hald" "$RF/vendor/bin/hw/smt-hald"
cp "$OUT_DIR/mapper.smt.so" "$RF/vendor/lib64/hw/mapper.smt.so"
chmod +x "$RF/vendor/bin/hw/smt-hald"

cat > "$RF/vendor/etc/vintf/manifest/mapper.smt.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="native">
        <name>mapper</name>
        <fqname>@5.0/smt</fqname>
    </hal>
</manifest>
XML

cat > "$RF/vendor/etc/vintf/manifest/health.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.health</name>
        <version>5</version>
        <fqname>IHealth/default</fqname>
    </hal>
</manifest>
XML

cat > "$RF/vendor/etc/vintf/manifest/power.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.power</name>
        <version>7</version>
        <fqname>IPower/default</fqname>
    </hal>
</manifest>
XML

ls -lh "$RF/vendor/bin/hw/smt-hald" "$RF/vendor/lib64/hw/mapper.smt.so"
