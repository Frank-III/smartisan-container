#!/usr/bin/env bash
# Stage the REAL ARM64 Android 17 + Smartisan OS 8.5 guest rootfs into rootfs.tar.gz.
# Source GSI tree (ARM64_GSI) is read-only — we NEVER write into it!
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARM64_GSI="${ARM64_GSI:?Set ARM64_GSI to your built arm64 guest system product output directory}"
EMU_REF="${EMU_REF:-}"
HAL_DIR="${1:-$ROOT/build/hal-arm64-v8a}"
OUT_TAR="${2:-$ROOT/build/rootfs-arm64.tar.gz}"
STAGE="$ROOT/build/stage-rootfs-arm64"

for req in "$ARM64_GSI/system" "$ARM64_GSI/apex" \
           "$HAL_DIR/smt-hald" "$HAL_DIR/mapper.smt.so" \
           "$HAL_DIR/vulkan.pastel.so" "$HAL_DIR/libsmt_keymint.so"; do
    [ -e "$req" ] || { echo "Missing required input: $req" >&2; exit 1; }
done

echo "=== [pack-rootfs] Staging REAL ARM64 Android 17 + Smartisan OS 8.5 ==="
rm -rf "$STAGE"
mkdir -p "$STAGE"/{system,system_ext,product,vendor/bin/hw,vendor/lib64/hw,vendor/etc/vintf/manifest,vendor/etc/permissions,vendor/etc/aconfig,apex,linkerconfig,data,dev,cache,storage,mnt,proc,sys,tmp,metadata}

# 1. Copy /system (64-bit only; skip raw .apex zips, 32-bit lib/, and heavy unused apps).
#    Place system_ext and product directly at root (/system_ext, /product) with relative symlinks
#    inside /system so both guest VFS and host props.cc read container files cleanly.
#    Preserve guest symlinks verbatim (e.g. /system/bin/linker64 -> /apex/com.android.runtime/bin/linker64).
rsync -a \
    --exclude='/lib/' \
    --exclude='/apex/' \
    --exclude='/system_ext/' \
    --exclude='/product/' \
    --exclude='/vendor/' \
    --exclude='/etc/permissions/android.software.webview.xml' \
    --exclude='/app/SmartisanCameraSmartisan3/' \
    --exclude='/app/SmartisanGallerySmartisan/' \
    --exclude='/app/SmartisanVoiceAssistantService/' \
    --exclude='/app/SmartisanHandShaker/' \
    --exclude='/app/SmartisanMagicFlow/' \
    --exclude='/app/SmartisanSearchConfig/' \
    --exclude='/app/SmartisanTextParticiple/' \
    --exclude='/app/SmartisanWeatherProvider/' \
    --exclude='/app/SecureElement/' \
    --exclude='/app/SimAppDialog/' \
    --exclude='/app/Stk/' \
    --exclude='/app/PrintSpooler/' \
    --exclude='/app/PrintRecommendationService/' \
    --exclude='/app/PacProcessor/' \
    --exclude='/app/PartnerBookmarksProvider/' \
    --exclude='/app/WallpaperBackup/' \
    --exclude='/priv-app/SmartisanVoiceAssistant/' \
    --exclude='/priv-app/SmartisanExpandService/' \
    --exclude='/priv-app/SmartisanIdeaPills/' \
    --exclude='/priv-app/SpeechSuite/' \
    --exclude='/priv-app/LiveWallpapersPicker/' \
    --exclude='/priv-app/SmartisanScreenRecorderSmartisan/' \
    --exclude='/priv-app/SmartisanInCallUISmartisan/' \
    --exclude='/priv-app/SmartisanMmsSmartisan/' \
    --exclude='/priv-app/SmartisanNumberAssistant/' \
    --exclude='/priv-app/SmartisanSmsParser/' \
    --exclude='/priv-app/TeleService/' \
    --exclude='/priv-app/TelephonyProvider/' \
    --exclude='/priv-app/MmsService/' \
    --exclude='/priv-app/CellBroadcastLegacyApp/' \
    --exclude='/priv-app/BlockedNumberProvider/' \
    --exclude='/priv-app/CallLogBackup/' \
    --exclude='/priv-app/BuiltInPrintService/' \
    --exclude='/priv-app/DeviceDiagnostics/' \
    --exclude='/priv-app/DynamicSystemInstallationService/' \
    --exclude='/priv-app/ManagedProvisioning/' \
    --exclude='/priv-app/LocalTransport/' \
    --exclude='/priv-app/ONS/' \
    --exclude='/priv-app/Tag/' \
    --exclude='/priv-app/DeviceAsWebcam/' \
    --exclude='/priv-app/BackupRestoreConfirmation/' \
    --exclude='/priv-app/SharedStorageBackup/' \
    --exclude='/priv-app/MtpService/' \
    "$ARM64_GSI/system/" "$STAGE/system/"

# 2. Copy /system_ext (skip raw .apex zips, 32-bit lib/, SetupWizard/SmartisanSetup so boot goes straight to Launcher,
#    and exclude cellular/PLP110-hardware/Lineage-extra background services so container stays under Android's 32 phantom-process cap).
rsync -a \
    --exclude='/lib/' \
    --exclude='/apex/' \
    --exclude='/app/WAPPushManager/' \
    --exclude='/app/Profiles/' \
    --exclude='/app/LocalContactsBackup/' \
    --exclude='/app/SmartisanCameraModes/' \
    --exclude='/app/SmartisanFeedback/' \
    --exclude='/app/SmartisanTnt/' \
    --exclude='/app/SimpleSettingsConfig/' \
    --exclude='/overlay/SmartisanPLP110Overlay.apk' \
    --exclude='/overlay/SmartisanPLP110WifiOverlay.apk' \
    --exclude='/priv-app/SimpleDeviceConfig/' \
    --exclude='/priv-app/SetupWizard/' \
    --exclude='/priv-app/SmartisanSetup/' \
    --exclude='/priv-app/ThemePicker/' \
    --exclude='/priv-app/Seedvault/' \
    --exclude='/priv-app/EmergencyInfo/' \
    --exclude='/priv-app/Updater/' \
    --exclude='/priv-app/AudioFX/' \
    --exclude='/priv-app/CarrierConfig/' \
    --exclude='/priv-app/GoogleFeedback/' \
    --exclude='/priv-app/LineageParts/' \
    --exclude='/priv-app/PLP110Audio/' \
    --exclude='/priv-app/PLP110Ims/' \
    --exclude='/priv-app/PLP110ImsNetwork/' \
    --exclude='/priv-app/PLP110Tunnel/' \
    --exclude='/priv-app/StatementService/' \
    --exclude='/priv-app/QuickAccessWallet/' \
    "$ARM64_GSI/system/system_ext/" "$STAGE/system_ext/"

# Strip excluded PLP110 hardware overlays from system_ext overlay config.xml so OverlayConfigParser
# does not throw IllegalStateException during Zygote preload.
if [ -f "$STAGE/system_ext/overlay/config/config.xml" ]; then
    sed -i '/org\.smartisanport\.overlay\.plp110/d' "$STAGE/system_ext/overlay/config/config.xml"
fi

# 3. Copy /product (skip raw .apex zips, 32-bit lib/, Play Store / TTS / TalkBack / unused GApps / sync / telephony,
#    keeping SmartisanGboard & core libs/overlays).
rsync -a \
    --exclude='/lib/' \
    --exclude='/apex/' \
    --exclude='/app/webview/' \
    --exclude='/app/LatinIME/' \
    --exclude='/app/SpeechServicesByGoogle/' \
    --exclude='/app/talkback/' \
    --exclude='/app/AuroraStore/' \
    --exclude='/app/Backgrounds/' \
    --exclude='/app/MarkupGoogle_v2/' \
    --exclude='/app/Jelly/' \
    --exclude='/app/GoogleCalendarSyncAdapter/' \
    --exclude='/app/GoogleContactsSyncAdapter/' \
    --exclude='/app/PrebuiltExchange3Google/' \
    --exclude='/app/PhotoTable/' \
    --exclude='/priv-app/Phonesky/' \
    --exclude='/priv-app/GoogleRestore/' \
    --exclude='/priv-app/Wellbeing/' \
    --exclude='/priv-app/AndroidAutoStub/' \
    --exclude='/priv-app/GooglePartnerSetup/' \
    --exclude='/priv-app/Dialer/' \
    --exclude='/priv-app/ImsServiceEntitlement/' \
    --exclude='/overlay/PLP110Ims*.apk' \
    "$ARM64_GSI/system/product/" "$STAGE/product/"

ln -sfn ../system_ext "$STAGE/system/system_ext"
ln -sfn ../product "$STAGE/system/product"
ln -sfn ../vendor "$STAGE/system/vendor"
ln -sfn system/etc "$STAGE/etc"

# 4. Copy flattened /apex (64-bit only; skip test/debug/legacy-vndk APEXes; trim com.android.virt VM images
#    while keeping its javalib/ + etc/classpaths/ + aconfig flags required by SystemServiceRegistry!).
SKIP_APEX=(
    com.android.art.testing
    com.android.art.debug
    com.android.vndk.v31
    com.android.vndk.v32
    com.android.vndk.v33
    com.android.vndk.v34
    com.android.adservices.fullmodule
    com.android.adservices.smallmodule
    com.android.devicelock-debug
    com.android.compos
    com.android.media.swcodec
    com.android.hardware.threadnetwork-simulation-rcp
)
is_skipped_apex() {
    local name="$1"
    for s in "${SKIP_APEX[@]}"; do
        [ "$name" = "$s" ] && return 0
    done
    return 1
}
STRIP_APEX_APPS=(
    com.android.bt
    com.android.cellbroadcast
    com.android.adservices
    com.android.devicelock
    com.android.rkpd
    com.android.ondevicepersonalization
    com.android.nfcservices
)
is_strip_apex_apps() {
    local name="$1"
    for s in "${STRIP_APEX_APPS[@]}"; do
        [ "$name" = "$s" ] && return 0
    done
    return 1
}
for ap in "$ARM64_GSI/apex/"*; do
    name="$(basename "$ap")"
    is_skipped_apex "$name" && continue
    if [ "$name" = "com.android.virt" ]; then
        mkdir -p "$STAGE/apex/com.android.virt"
        rsync -a --exclude='/lib/' --exclude='/bin/' --exclude='/app/' --exclude='/priv-app/' \
              --exclude='/etc/fs/' --exclude='/etc/microdroid*' --exclude='/etc/service_vm.bin' \
              --exclude='/etc/u-boot.bin' "$ap/" "$STAGE/apex/com.android.virt/"
    elif [ "$name" = "com.android.adservices" ]; then
        # Keep app/SdkSandbox (required by PackageManagerService.getRequiredSdkSandboxPackageName)
        # while omitting priv-app/AdServicesApk background process.
        mkdir -p "$STAGE/apex/$name"
        rsync -a --exclude='/lib/' --exclude='/priv-app/' "$ap/" "$STAGE/apex/$name/"
    elif [ "$name" = "com.android.devicelock" ]; then
        # Omit DeviceLockController APK and android.software.device_lock feature XML so SystemServer skips DeviceLockService.
        mkdir -p "$STAGE/apex/$name"
        rsync -a --exclude='/lib/' --exclude='/app/' --exclude='/priv-app/' --exclude='/etc/permissions/' "$ap/" "$STAGE/apex/$name/"
    elif [ "$name" = "com.android.mediaprovider" ]; then
        mkdir -p "$STAGE/apex/$name"
        rsync -a --exclude='/lib/' --exclude='/priv-app/Photopicker*' "$ap/" "$STAGE/apex/$name/"
    elif is_strip_apex_apps "$name"; then
        # Keep javalib/, lib64/, etc/ required by BOOTCLASSPATH & SystemServiceRegistry,
        # while omitting background APEX APKs for hardware/services absent in the container.
        mkdir -p "$STAGE/apex/$name"
        rsync -a --exclude='/lib/' --exclude='/app/' --exclude='/priv-app/' "$ap/" "$STAGE/apex/$name/"
    else
        rsync -a --exclude='/lib/' "$ap" "$STAGE/apex/"
    fi
done

# 5. Install our ARM64 container HALs into /vendor
#    KeyMint/SecureClock/SharedSecret are loaded in-process by smt-hald via libsmt_keymint.so (-1 daemon!).
cp -f "$HAL_DIR/smt-hald" "$STAGE/vendor/bin/hw/smt-hald"
cp -f "$HAL_DIR/libsmt_keymint.so" "$STAGE/vendor/lib64/hw/libsmt_keymint.so"
cp -f "$HAL_DIR/mapper.smt.so" "$STAGE/vendor/lib64/hw/mapper.smt.so"
cp -f "$HAL_DIR/vulkan.pastel.so" "$STAGE/vendor/lib64/hw/vulkan.pastel.so"
chmod 0755 "$STAGE/vendor/bin/hw/smt-hald"
chmod 0644 "$STAGE/vendor/lib64/hw/libsmt_keymint.so" "$STAGE/vendor/lib64/hw/mapper.smt.so" "$STAGE/vendor/lib64/hw/vulkan.pastel.so"

# 5b. Pre-build clean LineageSettingsProvider (v24) + LockSettingsService (v2) seed SQLite DBs
#     so smt-init pre-seeds trust_interface_hinted=1, trust_warnings=0, and lockscreen.disabled=1
#     before Zygote starts (zero Boot 1 Trust banner, zero Lockscreen, zero boot helper processes).
python3 - "$STAGE/system/etc/smt_seed_lineagesettings.db" "$STAGE/system/etc/smt_seed_locksettings.db" <<'PY'
import os, sqlite3, sys
lin_db, lock_db = sys.argv[1], sys.argv[2]

if os.path.exists(lin_db): os.remove(lin_db)
con = sqlite3.connect(lin_db)
cur = con.cursor()
cur.execute("PRAGMA journal_mode=DELETE;")
cur.execute("PRAGMA user_version=24;")
cur.execute("CREATE TABLE android_metadata (locale TEXT);")
cur.execute("INSERT INTO android_metadata (locale) VALUES ('en_US');")
for tbl in ("system", "secure", "global"):
    cur.execute(f"CREATE TABLE {tbl} (_id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT);")
    cur.execute(f"CREATE INDEX {tbl}Index1 ON {tbl} (name);")
cur.execute("INSERT INTO system (name, value) VALUES ('trust_interface_hinted', '1');")
cur.execute("INSERT INTO secure (name, value) VALUES ('trust_warnings', '0');")
con.commit()
con.close()
os.chmod(lin_db, 0o644)

if os.path.exists(lock_db): os.remove(lock_db)
con = sqlite3.connect(lock_db)
cur = con.cursor()
cur.execute("PRAGMA journal_mode=DELETE;")
cur.execute("PRAGMA user_version=2;")
cur.execute("CREATE TABLE android_metadata (locale TEXT);")
cur.execute("INSERT INTO android_metadata (locale) VALUES ('en_US');")
cur.execute("CREATE TABLE locksettings (_id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, user INTEGER, value TEXT);")
cur.execute("INSERT INTO locksettings (name, user, value) VALUES ('lockscreen.disabled', 0, '1');")
con.commit()
con.close()
os.chmod(lock_db, 0o644)
print(f"Generated {lin_db} (v24) and {lock_db} (v2)")
PY

# 6. Install base VINTF device manifest, device compatibility matrix, + HAL fragments
#    CRITICAL: libvintf's VintfObject ONLY loads /vendor/etc/vintf/manifest/*.xml fragments
#    after successfully loading the base /vendor/etc/vintf/manifest.xml, AND
#    VintfObject.verifyBuildAtBoot() requires /vendor/etc/vintf/compatibility_matrix.xml + sepolicy version!
cat > "$STAGE/vendor/etc/vintf/manifest.xml" <<'XML'
<manifest version="9.0" type="device" target-level="202604">
    <sepolicy>
        <version>202604</version>
    </sepolicy>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/compatibility_matrix.xml" <<'XML'
<compatibility-matrix version="9.0" type="device">
    <system-sdk>
        <version>37</version>
    </system-sdk>
</compatibility-matrix>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/allocator.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.graphics.allocator</name>
        <version>3</version>
        <fqname>IAllocator/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/hwc3.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.graphics.composer3</name>
        <version>5</version>
        <fqname>IComposer/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/mapper.smt.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="native">
        <name>mapper</name>
        <fqname>@5.0/smt</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/health.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.health</name>
        <version>5</version>
        <fqname>IHealth/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/power.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.power</name>
        <version>7</version>
        <fqname>IPower/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/android.hardware.security.keymint-service.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.security.keymint</name>
        <version>5</version>
        <fqname>IKeyMintDevice/default</fqname>
    </hal>
    <hal format="aidl">
        <name>android.hardware.security.keymint</name>
        <version>3</version>
        <fqname>IRemotelyProvisionedComponent/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/android.hardware.security.secureclock-service.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.security.secureclock</name>
        <fqname>ISecureClock/default</fqname>
    </hal>
</manifest>
XML

cat > "$STAGE/vendor/etc/vintf/manifest/android.hardware.security.sharedsecret-service.xml" <<'XML'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.security.sharedsecret</name>
        <fqname>ISharedSecret/default</fqname>
    </hal>
</manifest>
XML

# 7. Install vendor feature permissions (including USB host for SystemUI OTGController, multitouch, Vulkan, handheld core)
PERM_SRC=""
if [ -d "$ROOT/build/test-rootfs/vendor/etc/permissions" ]; then
    PERM_SRC="$ROOT/build/test-rootfs/vendor/etc/permissions"
elif [ -d "$EMU_REF/vendor/etc/permissions" ]; then
    PERM_SRC="$EMU_REF/vendor/etc/permissions"
fi
if [ -n "$PERM_SRC" ]; then
    for pf in "$PERM_SRC/"*.xml; do
        [ -f "$pf" ] && cp -f "$pf" "$STAGE/vendor/etc/permissions/"
    done
    # Exclude hardware feature XMLs for hardware not present in the unrooted container
    # (prevents UwbService Rust JNI abort on timeout, avoids Bluetooth/camera/biometrics churn,
    # and keeps KeyMint honestly reporting SOFTWARE rather than hardware keystore V4).
    rm -f "$STAGE/vendor/etc/permissions"/android.hardware.uwb.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.bluetooth*.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.camera.*.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.fingerprint*.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.identity_credential.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.hardware_keystore_V4.xml \
          "$STAGE/vendor/etc/permissions"/android.hardware.keystore.app_attest_key.xml
fi
cat > "$STAGE/vendor/etc/permissions/handheld_core_hardware.xml" <<'XML'
<?xml version="1.0" encoding="utf-8"?>
<permissions>
    <feature name="android.hardware.audio.output" />
    <feature name="android.hardware.touchscreen" />
    <feature name="android.hardware.screen.portrait" />
    <feature name="android.hardware.screen.landscape" />
    <feature name="android.hardware.sensor.accelerometer" />
    <feature name="android.hardware.sensor.compass" />

    <!-- Core container UI & windowing features (honestly omits telephony/bluetooth/camera/print/backup/managed_users) -->
    <feature name="android.software.app_widgets" />
    <feature name="android.software.home_screen" />
    <feature name="android.software.input_methods" />
    <feature name="android.software.cant_save_state" />
    <feature name="android.software.picture_in_picture" />
    <feature name="android.software.activities_on_secondary_displays" />
    <feature name="android.software.controls" />
    <feature name="android.hardware.security.model.compatible" />
</permissions>
XML
cat > "$STAGE/vendor/etc/permissions/android.hardware.usb.host.xml" <<'XML'
<?xml version="1.0" encoding="utf-8"?>
<permissions>
    <feature name="android.hardware.usb.host" />
</permissions>
XML

# 7b. Install valid Android 17 vendor aconfig storage files (required by aconfigd-system platform-init)
VENDOR_ACONFIG_SRC="$EMU_REF/vendor/etc/aconfig"
for af in package.map flag.map flag.val flag.info; do
    [ -s "$VENDOR_ACONFIG_SRC/$af" ] || { echo "Missing required vendor aconfig file: $VENDOR_ACONFIG_SRC/$af" >&2; exit 1; }
    cp -f "$VENDOR_ACONFIG_SRC/$af" "$STAGE/vendor/etc/aconfig/$af"
    chmod 0644 "$STAGE/vendor/etc/aconfig/$af"
done

# 8. Minimal vendor/build.prop
cat > "$STAGE/vendor/build.prop" <<'PROP'
ro.board.api_level=202604
ro.vendor.api_level=202604
ro.vendor.build.security_patch=2026-11-01
ro.hardware.gralloc=default
ro.hardware.egl=angle
ro.hardware.vulkan=pastel
ro.opengles.version=196610
ro.product.vendor.device=smartisan_container
ro.product.vendor.manufacturer=Smartisan
ro.product.vendor.model=Smartisan OS Container
PROP

# 9. Generate comprehensive linkerconfig/ld.config.txt covering all staged /apex/*/lib64 namespaces.
#    CRITICAL: Do NOT declare a separate "system" or "com_android_runtime" namespace!
#    libnativeloader's GetSystemNamespace() tries "system" first and falls back to "default"
#    (where the process's already-loaded libc.so/libdl.so/libm.so live). Declaring a separate
#    "system" namespace with bionic in search.paths makes product/app classloader namespaces
#    (e.g. product-clns-9 for Gboard, or any third-party app with native .so libs) dlopen a
#    SECOND copy of libc.so and fail with an IE TLS error!
python3 - "$STAGE" <<'PY'
import os, sys

stage = sys.argv[1]
apex_root = os.path.join(stage, "apex")
apexes = sorted(d for d in os.listdir(apex_root) if os.path.isdir(os.path.join(apex_root, d)))
search_paths = [
    "/system/lib64",
    "/system_ext/lib64",
    "/product/lib64",
    "/vendor/lib64",
    "/vendor/lib64/hw",
    "/apex/com.android.art/lib64",
    "/apex/com.android.runtime/lib64/bionic",
]
ns_paths = {
    "sphal": "/vendor/lib64:/vendor/lib64/hw",
    "vndk": "/system/lib64:/vendor/lib64",
    "rs": "/system/lib64:/vendor/lib64",
}
ns_names = ["sphal", "vndk", "rs"]
for a in apexes:
    lp = os.path.join(apex_root, a, "lib64")
    if os.path.isdir(lp):
        gp = f"/apex/{a}/lib64"
        if gp not in search_paths:
            search_paths.append(gp)
    if a == "com.android.runtime":
        # Never expose a second bionic search path outside "default".
        continue
    ns = a.replace(".", "_").replace("-", "_")
    if ns not in ns_names:
        ns_names.append(ns)
        ns_paths[ns] = f"/apex/{a}/lib64" if os.path.isdir(lp) else ""
search_paths.append("/system/lib64/bootstrap")
sp_str = ":".join(search_paths)
add_ns = ",".join(ns_names)

lines = [
    "dir.system = /system/bin",
    "dir.apex = /apex/com.android.art/bin",
    "dir.vendor = /vendor/bin",
    "dir.product = /product/bin",
    "dir.system_ext = /system_ext/bin",
    "",
]
for sec in ("system", "apex", "vendor", "product", "system_ext"):
    lines.append(f"[{sec}]")
    lines.append(f"additional.namespaces = {add_ns}")
    lines.append("namespace.default.isolated = false")
    lines.append("namespace.default.visible = true")
    lines.append(f"namespace.default.search.paths = {sp_str}")
    for ns in ns_names:
        lines.append(f"namespace.{ns}.isolated = false")
        lines.append(f"namespace.{ns}.visible = true")
        if ns_paths.get(ns):
            lines.append(f"namespace.{ns}.search.paths = {ns_paths[ns]}")
        lines.append(f"namespace.{ns}.links = default")
        lines.append(f"namespace.{ns}.link.default.allow_all_shared_libs = true")
    lines.append("")

out_path = os.path.join(stage, "linkerconfig", "ld.config.txt")
with open(out_path, "w") as f:
    f.write("\n".join(lines))
print(f"Generated {out_path} ({len(apexes)} apexes, {len(ns_names)} additional namespaces, no duplicate system/bionic)")
PY

# 10. Normalize permissions (generic_arm64 files have 0700/0600 permissions; skip symlinks!)
find "$STAGE" ! -type l -exec chmod a+rX {} +

# NOTE: Do NOT stub setuid/setgid/setresuid in guest libc.so!
# Android 15/17 unrooted app seccomp uses SECCOMP_RET_TRAP, so smtrt's SIGSYS handler
# intercepts and virtualizes UIDs cleanly in SharedArena.

echo "=== Staged rootfs size ==="
du -sh "$STAGE" "$STAGE"/* | sort -hr | head -n 12

echo "=== Compressing $OUT_TAR (nice -n 19, gzip -1 for fast extract & build) ==="
mkdir -p "$(dirname "$OUT_TAR")"
nice -n 19 tar --format=gnu --owner=0 --group=0 -C "$STAGE" -cf - . \
    | nice -n 19 gzip -1 > "$OUT_TAR"
ls -lh "$OUT_TAR"
