#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NDK=${ANDROID_NDK_ROOT:-${ANDROID_HOME:?}/ndk/27.2.12479018}

echo "=== Building smtrt for host Linux x86_64 ==="
cmake -S "$ROOT/runtime" -B "$ROOT/build/linux-x86_64" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build/linux-x86_64"

echo "=== Building smtrt for Android x86_64 ==="
cmake -S "$ROOT/runtime" -B "$ROOT/build/android-x86_64" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=x86_64 \
  -DANDROID_PLATFORM=android-31 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build/android-x86_64"

echo "=== Building smtrt for Android arm64-v8a ==="
cmake -S "$ROOT/runtime" -B "$ROOT/build/android-arm64-v8a" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-31 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build/android-arm64-v8a"

ls -lh "$ROOT/build/linux-x86_64/smtrt" \
       "$ROOT/build/android-x86_64/smtrt" \
       "$ROOT/build/android-arm64-v8a/smtrt"
