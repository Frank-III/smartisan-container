#!/usr/bin/env bash
# Local Linux verification of smtrt running real Android 17 + Smartisan OS binaries
# from ../smartisan-port without root or VM.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
EMU=${EMU_ROOT:-$ROOT/../smartisan-port/lineage/out/target/product/emu64x}
RF="$ROOT/build/test-rootfs"
SMTRT="$ROOT/build/linux-x86_64/smtrt"

[ -x "$SMTRT" ] || "$ROOT/scripts/build-runtime.sh"
[ -d "$EMU/system" ] || { echo "Missing emu64x build at $EMU"; exit 1; }

mkdir -p "$RF"/{apex,data/local/tmp,dev,linkerconfig,cache,storage,mnt}
ln -sfn com.android.art.debug "$RF/apex/com.android.art"

# Generate unified linkerconfig/ld.config.txt covering all flattened APEXes.
APEX_LIBS=$(for d in "$EMU"/apex/*/lib64; do [ -d "$d" ] && echo -n "/apex/$(basename "$(dirname "$d")")/lib64:"; done)
PATHS="/system/lib64:/system_ext/lib64:/product/lib64:/vendor/lib64:/apex/com.android.art/lib64:/apex/com.android.runtime/lib64/bionic:${APEX_LIBS}/system/lib64/bootstrap"
gen_sec() {
  echo "[$1]"
  echo "additional.namespaces = system,sphal,vndk,rs,com_android_art,com_android_i18n,com_android_conscrypt"
  echo "namespace.default.isolated = false"
  echo "namespace.default.visible = true"
  echo "namespace.default.search.paths = ${PATHS}"
  for ns in system sphal vndk rs com_android_art com_android_i18n com_android_conscrypt; do
    echo "namespace.${ns}.isolated = false"
    echo "namespace.${ns}.visible = true"
    echo "namespace.${ns}.search.paths = ${PATHS}"
    echo "namespace.${ns}.links = default"
    echo "namespace.${ns}.link.default.allow_all_shared_libs = true"
  done
  echo
}
{
  echo "dir.system = /system/bin"
  echo "dir.apex = /apex/com.android.art/bin"
  echo "dir.apexdebug = /apex/com.android.art.debug/bin"
  echo "dir.vendor = /vendor/bin"
  echo "dir.product = /product/bin"
  echo "dir.system_ext = /system_ext/bin"
  echo
  for s in system apex apexdebug vendor product system_ext; do gen_sec "$s"; done
} > "$RF/linkerconfig/ld.config.txt"

echo "=== [1/3] Android 17 shell, fake root, SELinux, system properties ==="
"$SMTRT" --rootfs "$RF" --lower "$EMU" --run /system/bin/sh -c '
  id
  uname -n
  echo "ro.smartisan.os=$(getprop ro.smartisan.os)"
  echo "ro.sf.lcd_density=$(getprop ro.sf.lcd_density)"
  echo "ro.build.version.sdk=$(getprop ro.build.version.sdk)"
'

echo "=== [2/3] Android 17 servicemanager + service list over virtual /dev/binder ==="
"$SMTRT" --rootfs "$RF" --lower "$EMU" --run /system/bin/sh -c '
  /system/bin/servicemanager &
  SM_PID=$!
  sleep 0.3
  /system/bin/service list
  kill $SM_PID 2>/dev/null || true
  wait $SM_PID 2>/dev/null || true
'

echo "=== [3/3] Android 17 ART VM loading Smartisan OS framework.jar ==="
mkdir -p "$ROOT/build/probe"
cat > "$ROOT/build/probe/SmartisanCheck.java" <<'JAVA'
public class SmartisanCheck {
    public static void main(String[] args) throws Exception {
        ClassLoader cl = ClassLoader.getSystemClassLoader();
        Class<?> amEx = Class.forName("android.app.ActivityManagerSmtEx", false, cl);
        Class<?> dispEx = Class.forName("android.view.DisplaySmtEx", false, cl);
        Class<?> dt = Class.forName("smartisanos.util.DeviceType", false, cl);
        System.out.println("  VM:     " + System.getProperty("java.vm.name") + " " + System.getProperty("java.vm.version"));
        System.out.println("  Loaded: " + amEx.getName());
        System.out.println("  Loaded: " + dispEx.getName());
        System.out.println("  Loaded: " + dt.getName());
    }
}
JAVA
"$JAVA_HOME/bin/javac" --release 11 "$ROOT/build/probe/SmartisanCheck.java"
"$ANDROID_HOME/build-tools/35.0.0/d8" --output "$RF/data/local/tmp/probe.jar" "$ROOT/build/probe/SmartisanCheck.class"
BCP="/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/apex/com.android.i18n/javalib/core-icu4j.jar:/apex/com.android.conscrypt/javalib/conscrypt.jar:/system/framework/framework.jar:/system/framework/framework-graphics.jar:/system/framework/ext.jar"
"$SMTRT" --rootfs "$RF" --lower "$EMU" --run /apex/com.android.art/bin/dalvikvm64 \
  -Xnoimage-dex2oat -Xusejit:false -Xverify:none \
  -Xbootclasspath:"$BCP" \
  -cp /data/local/tmp/probe.jar SmartisanCheck

echo "=== ALL 3 LINUX CONTAINER TESTS PASSED ==="
