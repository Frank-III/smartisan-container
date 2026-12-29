package com.smartisan.container;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.os.Build;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.StatFs;
import android.system.Os;
import android.system.OsConstants;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.text.SimpleDateFormat;
import java.util.ArrayDeque;
import java.util.Date;
import java.util.Locale;
import java.util.Map;
import java.util.TimeZone;
import java.util.zip.GZIPInputStream;

public class MainActivity extends Activity implements SurfaceHolder.Callback {
    private static final String TAG = "SmartisanContainer";
    private static final String TRACE_FILE_NAME = "last_trace.log";
    private static final long MIN_FREE_BYTES_FOR_UNPACK = 3_500_000_000L; // 3.5 GB headroom for ~2.3 GB rootfs
    private static final int MAX_GUEST_PROCS = 28;
    private int maxRssMb = 2048;
    private String defaultTelemetry =
            "Limits: 24 boot / 28 steady procs · 2048 MB RSS · Synced pre-step trace";

    private long appVersionCode = 0;
    private String appVersionName = "unknown";
    private String appVersionTag = "unknown";
    private String stageMarker = ".staged_arm64";

    private LinearLayout displayContainer;
    private View cutoutSpacer;
    private FrameLayout displayFrame;
    private SurfaceView surfaceView;
    private LinearLayout bottomNavBar;
    private LinearLayout collapsedNavBar;
    private Button btnExpandNav;
    private boolean readyLogged = false;
    private View controlPanel;
    private TextView statusLabel;
    private TextView telemetryLabel;
    private TextView logView;
    private ScrollView logScroll;
    private Button btnUnpack;
    private Button btnStage1a;
    private Button btnStage1b;
    private Button btnStage1c;
    private Button btnStage1d;
    private Button btnL1;
    private Button btnL2;
    private Button btnL3a;
    private Button btnL3b;
    private Button btnL3c;
    private Button btnL4;
    private Button btnStage1;
    private Button btnStage2;
    private Button btnStage2b;
    private Button btnStage3;
    private Button btnStopPanel;
    private Button btnPresetOn;
    private Button btnPresetOff;
    private CheckBox cbVmaNoop;
    private CheckBox cbTaggedNoop;
    private CheckBox cbAnonMmapFp;
    private CheckBox cbThreadHelpers;
    private CheckBox cbMfdNoexec;
    private CheckBox cbMadviseGuard;
    private CheckBox cbAnonExec;

    // Process-scoped container state so the guest survives MainActivity destruction/recreation
    // while running under ContainerService (e.g. 15 min in background or host memory pressure).
    private static final Object sessionLock = new Object();
    private static long sessionSeq = 0;
    private static volatile long activeSessionId = 0;
    private static volatile Process containerProcess;
    private static volatile int containerPgid = 0;
    private static volatile boolean running = false;
    private static volatile boolean extracting = false;
    private static volatile boolean stopRequested = false;
    private static volatile boolean displayVisible = false;
    private static volatile boolean navCollapsed = false;
    private static volatile int dispW = 1080;
    private static volatile int dispH = 2400;
    private static volatile int dispDpi = 420;
    private static volatile String sockName;
    private static volatile File traceFile;
    private static volatile String lastStatusText = "Idle (nothing auto-starts; no step retries)";
    private static volatile String lastTelemetryText = null;
    private static final ArrayDeque<String> logLines = new ArrayDeque<>();
    private static final Object traceLock = new Object();
    private static volatile MainActivity activeActivity = null;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    private void loadAppVersionFromPackage() {
        try {
            PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            appVersionCode = pi.getLongVersionCode();
            appVersionName = (pi.versionName != null && !pi.versionName.isEmpty())
                    ? pi.versionName : String.valueOf(appVersionCode);
            appVersionTag = "v" + appVersionCode + " (" + appVersionName + ")";
            stageMarker = ".staged_v" + appVersionCode + "_arm64";
        } catch (Throwable t) {
            appVersionCode = 0;
            appVersionName = "unknown";
            appVersionTag = "v0";
            stageMarker = ".staged_arm64";
        }
    }

    private final Runnable frameWatcher = new Runnable() {
        @Override
        public void run() {
            if (!running || displayVisible) return;
            if (DisplayBridge.nativeGetFrameCount() > 0) {
                showDisplayMode();
                return;
            }
            mainHandler.postDelayed(this, 150);
        }
    };

    private void syncTrace(String msg) {
        String ts = new SimpleDateFormat("HH:mm:ss.SSS", Locale.US).format(new Date());
        String line = "[" + ts + " java] " + msg;
        Log.i(TAG, "[trace] " + msg);
        synchronized (traceLock) {
            if (traceFile == null) return;
            boolean existed = traceFile.exists();
            try (FileOutputStream fos = new FileOutputStream(traceFile, true)) {
                fos.write((line + "\n").getBytes(StandardCharsets.UTF_8));
                fos.flush();
                fos.getFD().sync();
            } catch (Throwable t) {
                Log.w(TAG, "syncTrace failed: " + t.getMessage());
            }
            if (!existed) {
                fsyncDirectory(traceFile.getParentFile());
            }
        }
    }

    private static void fsyncDirectory(File dir) {
        if (dir == null || !dir.isDirectory()) return;
        FileDescriptor fd = null;
        try {
            fd = Os.open(dir.getAbsolutePath(), OsConstants.O_RDONLY, 0);
            Os.fsync(fd);
        } catch (Throwable ignored) {
        } finally {
            if (fd != null) {
                try { Os.close(fd); } catch (Throwable ignored) {}
            }
        }
    }

    private void computeGuestGeometry(int physW, int physH, int physDpi) {
        if (physW <= 0 || physH <= 0) return;
        // Full native resolution up to display_proto.h MAX_WIDTH(1440) x MAX_HEIGHT(3200),
        // preserving exact physW:physH aspect ratio in portrait, landscape, and foldable inner modes
        // (e.g. tall bar phones 1264x2512 @560, foldable cover/inner screens).
        int shortCap = 1280;
        int longCap = 2800;

        float scale = 1.0f;
        int shortSide = Math.min(physW, physH);
        int longSide = Math.max(physW, physH);
        if (shortSide > shortCap) scale = Math.min(scale, (float) shortCap / shortSide);
        if (longSide * scale > longCap) scale = Math.min(scale, (float) longCap / longSide);
        if (physW * scale > 1440f) scale = Math.min(scale, 1440f / physW);
        if (physH * scale > 3200f) scale = Math.min(scale, 3200f / physH);

        dispW = Math.max(320, Math.min(1440, Math.round(physW * scale) & ~3));
        dispH = Math.max(480, Math.min(3200, Math.round(physH * scale) & ~3));
        dispDpi = Math.max(160, Math.min(560, Math.round(physDpi * ((float) dispW / (float) physW))));
    }

    private void setKeepScreenAwake(boolean awake) {
        runOnUiThread(() -> {
            Window win = getWindow();
            if (awake) win.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            else win.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        });
    }

    private void setFullscreenMode(boolean enable) {
        Window win = getWindow();
        WindowInsetsController ctrl = win.getInsetsController();
        if (enable) {
            win.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            if (ctrl != null) {
                ctrl.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                ctrl.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            if (!running && !extracting) {
                win.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            }
            if (ctrl != null) {
                ctrl.show(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
            }
        }
    }

    private void computeHostRssLimitMb() {
        try {
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                long totalMb = mi.totalMem / (1024L * 1024L);
                // Size PSS safety cap proportionally to host RAM (25%, clamped 2048..4096 MB)
                // so 12-16 GB phones never thrash-trim at 1.5 GB while 6-8 GB devices stay safe.
                long budget = Math.max(2048L, Math.min(4096L, totalMb / 4L));
                maxRssMb = (int) budget;
            }
        } catch (Throwable ignored) {
            maxRssMb = 2048;
        }
        defaultTelemetry = "Limits: 24 boot / 28 steady procs · " + maxRssMb + " MB RSS · Cached-only trim";
    }

    private void updateSurfaceLayoutForContainer(int fw, int fh) {
        if (surfaceView == null || fw <= 0 || fh <= 0) return;
        int availW = Math.max(1, fw - displayFrame.getPaddingLeft() - displayFrame.getPaddingRight());
        int availH = Math.max(1, fh - displayFrame.getPaddingTop() - displayFrame.getPaddingBottom());
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) surfaceView.getLayoutParams();
        int targetW = availW;
        int targetH = availH;
        if (running && dispW > 0 && dispH > 0) {
            float frameAspect = (float) availW / (float) availH;
            float guestAspect = (float) dispW / (float) dispH;
            float ratio = Math.max(frameAspect / guestAspect, guestAspect / frameAspect);
            // If host rotated or folded/unfolded (aspect differs > 5%), preserve exact guest
            // aspect ratio centered with letterboxing/pillarboxing so picture is never stretched
            // and touch stays pixel-accurate (while hiding/showing bottom bar stays full-bleed).
            if (ratio > 1.05f) {
                if (frameAspect > guestAspect) {
                    targetH = availH;
                    targetW = Math.max(1, Math.round(availH * guestAspect));
                } else {
                    targetW = availW;
                    targetH = Math.max(1, Math.round(availW / guestAspect));
                }
            }
        }
        if (lp.width != targetW || lp.height != targetH || lp.gravity != Gravity.CENTER) {
            lp.width = targetW;
            lp.height = targetH;
            lp.gravity = Gravity.CENTER;
            surfaceView.setLayoutParams(lp);
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        activeActivity = this;
        loadAppVersionFromPackage();
        computeHostRssLimitMb();
        if (lastTelemetryText == null) lastTelemetryText = defaultTelemetry;
        ContainerService.setStopCallback(reason -> {
            MainActivity act = activeActivity;
            if (act != null) {
                act.stopContainer(reason);
            } else {
                stopContainerHeadless(getApplicationContext(), reason);
            }
        });
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setDecorFitsSystemWindows(false);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(lp);

        Rect bounds = getWindowManager().getCurrentWindowMetrics().getBounds();
        DisplayMetrics dm = getResources().getDisplayMetrics();
        int initialNavPx = (int) (46 * dm.density);
        if (!running) {
            computeGuestGeometry(bounds.width(), Math.max(480, bounds.height() - initialNavPx), dm.densityDpi);
        }
        if (sockName == null) sockName = "smartisan_display_" + android.os.Process.myPid();
        if (traceFile == null) traceFile = new File(getFilesDir(), TRACE_FILE_NAME);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(22, 20, 19));

        // Non-overlapping vertical display container:
        //   [top cutout spacer (0px on under-display camera phones, exact cutout inset on punch-hole phones)]
        //   [displayFrame holding centered guest SurfaceView (weight=1 — 100% free of bars & cutout)]
        //   [bottom host control bar (Back / Home / Recents / Stop / Hide) OR thin non-overlapping restore handle]
        displayContainer = new LinearLayout(this);
        displayContainer.setOrientation(LinearLayout.VERTICAL);
        displayContainer.setBackgroundColor(Color.rgb(22, 20, 19));

        cutoutSpacer = new View(this);
        cutoutSpacer.setBackgroundColor(Color.rgb(22, 20, 19));
        displayContainer.addView(cutoutSpacer, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0));

        displayFrame = new FrameLayout(this);
        displayFrame.setBackgroundColor(Color.BLACK);
        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        surfaceView.setOnTouchListener((v, ev) -> handleTouch(v, ev));
        displayFrame.addView(surfaceView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
                Gravity.CENTER));
        displayFrame.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or_, ob) -> {
            int fw = r - l;
            int fh = b - t;
            if (fw > 0 && fh > 0) {
                if (!running) {
                    computeGuestGeometry(fw, fh, getResources().getDisplayMetrics().densityDpi);
                }
                updateSurfaceLayoutForContainer(fw, fh);
            }
        });
        displayContainer.addView(displayFrame, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1.0f));

        bottomNavBar = new LinearLayout(this);
        bottomNavBar.setOrientation(LinearLayout.HORIZONTAL);
        bottomNavBar.setGravity(Gravity.CENTER);
        bottomNavBar.setBackgroundColor(Color.rgb(22, 20, 19));
        int navPad = (int) (4 * dm.density);
        bottomNavBar.setPadding(navPad, navPad, navPad, navPad);

        int btnGap = (int) (4 * dm.density);
        LinearLayout.LayoutParams navBackLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);
        navBackLp.rightMargin = btnGap;
        LinearLayout.LayoutParams navHomeLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);
        navHomeLp.rightMargin = btnGap;
        LinearLayout.LayoutParams navRecentsLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.15f);
        navRecentsLp.rightMargin = btnGap;
        LinearLayout.LayoutParams navStopLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f);
        navStopLp.rightMargin = btnGap;
        LinearLayout.LayoutParams navHideLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f);

        Button btnGuestBack = makePillButton("◀ Back", Color.rgb(54, 50, 46), dm.density);
        btnGuestBack.setOnClickListener(v -> DisplayBridge.nativeSendInput(DisplayBridge.INPUT_KEY_BACK, 0, 0, 0));
        bottomNavBar.addView(btnGuestBack, navBackLp);

        Button btnGuestHome = makePillButton("● Home", Color.rgb(54, 50, 46), dm.density);
        btnGuestHome.setOnClickListener(v -> DisplayBridge.nativeSendInput(DisplayBridge.INPUT_KEY_HOME, 0, 0, 0));
        bottomNavBar.addView(btnGuestHome, navHomeLp);

        Button btnGuestRecents = makePillButton("▢ Recents", Color.rgb(54, 50, 46), dm.density);
        btnGuestRecents.setOnClickListener(v -> DisplayBridge.nativeSendInput(DisplayBridge.INPUT_KEY_RECENTS, 0, 0, 0));
        bottomNavBar.addView(btnGuestRecents, navRecentsLp);

        Button btnStopOs = makePillButton("Stop", Color.rgb(198, 47, 36), dm.density);
        btnStopOs.setOnClickListener(v -> stopContainer("Stopped"));
        bottomNavBar.addView(btnStopOs, navStopLp);

        Button btnCollapseNav = makePillButton("Hide ▾", Color.rgb(44, 40, 38), dm.density);
        btnCollapseNav.setOnClickListener(v -> {
            navCollapsed = true;
            bottomNavBar.setVisibility(View.GONE);
            if (collapsedNavBar != null && displayVisible) collapsedNavBar.setVisibility(View.VISIBLE);
        });
        bottomNavBar.addView(btnCollapseNav, navHideLp);

        displayContainer.addView(bottomNavBar, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        // Slim non-overlapping bottom restore bar (BELOW SurfaceView — zero overlap with guest screen!)
        collapsedNavBar = new LinearLayout(this);
        collapsedNavBar.setOrientation(LinearLayout.HORIZONTAL);
        collapsedNavBar.setGravity(Gravity.CENTER);
        collapsedNavBar.setBackgroundColor(Color.rgb(18, 16, 15));
        collapsedNavBar.setVisibility(View.GONE);
        int cPad = (int) (2 * dm.density);
        collapsedNavBar.setPadding(cPad, cPad, cPad, cPad);
        btnExpandNav = new Button(this);
        btnExpandNav.setText("▲ Show bar");
        btnExpandNav.setAllCaps(false);
        btnExpandNav.setSingleLine(true);
        btnExpandNav.setTextColor(Color.rgb(200, 192, 182));
        btnExpandNav.setTextSize(9.5f);
        btnExpandNav.setMinWidth(0);
        btnExpandNav.setMinimumWidth(0);
        btnExpandNav.setMinHeight(0);
        btnExpandNav.setMinimumHeight((int) (18 * dm.density));
        GradientDrawable expBg = new GradientDrawable();
        expBg.setColor(Color.rgb(42, 38, 36));
        expBg.setCornerRadius(6 * dm.density);
        btnExpandNav.setBackground(expBg);
        btnExpandNav.setPadding((int) (12 * dm.density), (int) (1 * dm.density),
                (int) (12 * dm.density), (int) (1 * dm.density));
        View.OnClickListener restoreListener = v -> {
            navCollapsed = false;
            collapsedNavBar.setVisibility(View.GONE);
            bottomNavBar.setVisibility(View.VISIBLE);
        };
        btnExpandNav.setOnClickListener(restoreListener);
        collapsedNavBar.setOnClickListener(restoreListener);
        collapsedNavBar.addView(btnExpandNav, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        displayContainer.addView(collapsedNavBar, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        root.addView(displayContainer, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        controlPanel = buildControlPanel(dm.density);
        root.addView(controlPanel, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        root.setOnApplyWindowInsetsListener((v, insets) -> {
            int topCutout = 0;
            int leftCutout = 0;
            int rightCutout = 0;
            DisplayCutout dc = insets.getDisplayCutout();
            if (dc != null) {
                topCutout = Math.max(0, dc.getSafeInsetTop());
                leftCutout = Math.max(0, dc.getSafeInsetLeft());
                rightCutout = Math.max(0, dc.getSafeInsetRight());
            }
            if (cutoutSpacer != null) {
                LinearLayout.LayoutParams spLp = (LinearLayout.LayoutParams) cutoutSpacer.getLayoutParams();
                if (spLp.height != topCutout) {
                    spLp.height = topCutout;
                    cutoutSpacer.setLayoutParams(spLp);
                }
            }
            if (displayFrame != null && (displayFrame.getPaddingLeft() != leftCutout
                    || displayFrame.getPaddingRight() != rightCutout)) {
                displayFrame.setPadding(leftCutout, 0, rightCutout, 0);
                if (displayFrame.getWidth() > 0 && displayFrame.getHeight() > 0) {
                    updateSurfaceLayoutForContainer(displayFrame.getWidth(), displayFrame.getHeight());
                }
            }
            return insets;
        });

        setContentView(root);
        if (running) {
            // Re-attaching to an already-running container (e.g. Activity recreated after 15 min away)!
            readyLogged = true;
            if (statusLabel != null) statusLabel.setText(lastStatusText);
            if (telemetryLabel != null && lastTelemetryText != null) telemetryLabel.setText(lastTelemetryText);
            appendLog("Reattached to running Smartisan OS session (" + dispW + "x" + dispH + "@" + dispDpi + "dpi).");
            if (displayVisible) {
                showDisplayMode();
            } else {
                mainHandler.postDelayed(frameWatcher, 150);
            }
        } else {
            showPreviousTraceTail();
            if (statusLabel != null && lastStatusText != null) statusLabel.setText(lastStatusText);
            // Wait for first measured layout pass of displayFrame so Ready reports exact true geometry!
            displayFrame.post(() -> {
                if (readyLogged) return;
                readyLogged = true;
                int fw = displayFrame.getWidth();
                int fh = displayFrame.getHeight();
                if (!running && fw > 0 && fh > 0) {
                    computeGuestGeometry(fw, fh, getResources().getDisplayMetrics().densityDpi);
                }
                File rootfsDir = new File(getFilesDir(), "rootfs");
                boolean hasMarker = hasValidRootfsMarker(rootfsDir);
                boolean hasBundledAsset = findStoredZipEntry(getApplicationInfo().sourceDir, "assets/rootfs.tar.gz") != null;
                appendLog("Ready (" + appVersionTag + " staged boot, nothing auto-starts). Guest: " + dispW + "x" + dispH + "@" + dispDpi
                        + "dpi | RSS cap: " + maxRssMb + "MB | rootfs=" + (hasMarker ? "UNPACKED" : "NOT_UNPACKED")
                        + " | apk_asset=" + (hasBundledAsset ? "FULL" : "LITE_NO_ROOTFS")
                        + " | switches=[" + switchesSummary() + "]");
                syncTrace("app onCreate ready (" + appVersionTag + " geom=" + dispW + "x" + dispH + "@" + dispDpi
                        + " rssCap=" + maxRssMb + "MB rootfsMarker=" + hasMarker + " bundledAsset=" + hasBundledAsset
                        + " switches=[" + switchesSummary() + "])");
            });
        }
        refreshUiState();
    }

    private boolean isSwitchOn(CheckBox cb) {
        return cb == null || cb.isChecked();
    }

    private String switchesSummary() {
        int vma = isSwitchOn(cbVmaNoop) ? 1 : 0;
        int tag = isSwitchOn(cbTaggedNoop) ? 1 : 0;
        int fp = isSwitchOn(cbAnonMmapFp) ? 1 : 0;
        int th = isSwitchOn(cbThreadHelpers) ? 1 : 0;
        int mfd = isSwitchOn(cbMfdNoexec) ? 1 : 0;
        int madv = isSwitchOn(cbMadviseGuard) ? 1 : 0;
        int aexec = isSwitchOn(cbAnonExec) ? 1 : 0;
        int mask = vma | (tag << 1) | (fp << 2) | (th << 3) | (mfd << 4) | (madv << 5) | (aexec << 6);
        return "vma_noop=" + vma + " tagged_noop=" + tag + " anon_mmap_fp=" + fp
                + " thread_helpers=" + th + " mfd_noexec=" + mfd
                + " madvise_guard=" + madv + " anon_exec=" + aexec
                + " (0x" + Integer.toHexString(mask) + ")";
    }

    private CheckBox makeSwitchBox(String label, boolean checked) {
        CheckBox cb = new CheckBox(this);
        cb.setText(label);
        cb.setChecked(checked);
        cb.setTextColor(Color.rgb(220, 212, 200));
        cb.setTextSize(10f);
        return cb;
    }

    private void setAllSwitches(boolean on) {
        if (cbVmaNoop != null) cbVmaNoop.setChecked(on);
        if (cbTaggedNoop != null) cbTaggedNoop.setChecked(on);
        if (cbAnonMmapFp != null) cbAnonMmapFp.setChecked(on);
        if (cbThreadHelpers != null) cbThreadHelpers.setChecked(on);
        if (cbMfdNoexec != null) cbMfdNoexec.setChecked(on);
        // Safety lock: keep at least one memory-mapping compatibility guard enabled.
        if (cbMadviseGuard != null) cbMadviseGuard.setChecked(true);
        if (cbAnonExec != null) cbAnonExec.setChecked(true);
        appendLog("Switches set -> [" + switchesSummary() + "]");
    }

    private void enforceGuardSafetyLock(CheckBox changed, boolean isChecked) {
        if (!isChecked && !isSwitchOn(cbMadviseGuard) && !isSwitchOn(cbAnonExec)) {
            changed.setChecked(true);
            String msg = "Safety lock: at least one of madv_guard or anon_exec must stay ON.";
            appendLog(msg);
            setStatus(msg);
        }
    }

    private void showPreviousTraceTail() {
        if (traceFile == null || !traceFile.exists()) return;
        try (BufferedReader br = new BufferedReader(new InputStreamReader(new FileInputStream(traceFile), StandardCharsets.UTF_8))) {
            ArrayDeque<String> tail = new ArrayDeque<>();
            boolean seenCurrentVersion = false;
            String markerPrefix = "app onCreate ready (" + appVersionTag;
            String l;
            while ((l = br.readLine()) != null) {
                if (l.contains(markerPrefix)) {
                    seenCurrentVersion = true;
                    tail.clear();
                }
                if (seenCurrentVersion) {
                    tail.addLast(l);
                    while (tail.size() > 8) tail.removeFirst();
                }
            }
            if (!tail.isEmpty()) {
                appendLog("--- Last synced trace (" + appVersionTag + ") ---");
                for (String s : tail) {
                    Log.i(TAG, "[prev-trace] " + s);
                    appendLog(s);
                }
                appendLog("--- End previous trace ---");
            }
        } catch (Throwable ignored) {}
    }

    private boolean hasValidRootfsMarker(File rootfsDir) {
        return new File(rootfsDir, stageMarker).exists();
    }

    private Button makePillButton(String text, int bgColor, float density) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setSingleLine(true);
        b.setTextColor(Color.rgb(248, 244, 236));
        b.setTextSize(11f);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(0);
        b.setMinimumHeight((int) (34 * density));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(bgColor);
        bg.setCornerRadius(8 * density);
        b.setBackground(bg);
        int hPad = (int) (6 * density);
        int vPad = (int) (5 * density);
        b.setPadding(hPad, vPad, hPad, vPad);
        return b;
    }

    private View buildControlPanel(float density) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setBackgroundColor(Color.rgb(24, 22, 20));
        int pad = (int) (14 * density);
        box.setPadding(pad, (int) (28 * density), pad, (int) (12 * density));

        View emblem = new ContainerEmblemView(this);
        int iconPx = (int) (42 * density);
        LinearLayout.LayoutParams iconLp = new LinearLayout.LayoutParams(iconPx, iconPx);
        iconLp.bottomMargin = (int) (4 * density);
        box.addView(emblem, iconLp);

        TextView title = new TextView(this);
        title.setText("Smartisan OS Container v" + appVersionCode);
        title.setSingleLine(true);
        title.setTextColor(Color.rgb(245, 239, 228));
        title.setTextSize(17.5f);
        title.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
        title.setGravity(Gravity.CENTER);
        box.addView(title);

        statusLabel = new TextView(this);
        statusLabel.setText("Idle (nothing auto-starts; no step retries)");
        statusLabel.setTextColor(Color.rgb(184, 174, 160));
        statusLabel.setTextSize(11.5f);
        statusLabel.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        stLp.topMargin = (int) (2 * density);
        box.addView(statusLabel, stLp);

        telemetryLabel = new TextView(this);
        telemetryLabel.setText(defaultTelemetry);
        telemetryLabel.setTextColor(Color.rgb(138, 128, 118));
        telemetryLabel.setTextSize(10.5f);
        telemetryLabel.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams telLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        telLp.topMargin = (int) (2 * density);
        telLp.bottomMargin = (int) (6 * density);
        box.addView(telemetryLabel, telLp);

        LinearLayout.LayoutParams btnLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        btnLp.bottomMargin = (int) (4 * density);

        // Independently toggleable runtime switches (recorded before every step!)
        LinearLayout swRow1 = new LinearLayout(this);
        swRow1.setOrientation(LinearLayout.HORIZONTAL);
        cbVmaNoop = makeSwitchBox("vma_noop", true);
        cbTaggedNoop = makeSwitchBox("tagged_noop", true);
        cbAnonMmapFp = makeSwitchBox("anon_mmap_fp", true);
        LinearLayout.LayoutParams thirdLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);
        swRow1.addView(cbVmaNoop, thirdLp);
        swRow1.addView(cbTaggedNoop, thirdLp);
        swRow1.addView(cbAnonMmapFp, thirdLp);
        box.addView(swRow1, btnLp);

        LinearLayout swRow2 = new LinearLayout(this);
        swRow2.setOrientation(LinearLayout.HORIZONTAL);
        cbThreadHelpers = makeSwitchBox("thread_hlp", true);
        cbMfdNoexec = makeSwitchBox("mfd_noexec", true);
        cbMadviseGuard = makeSwitchBox("madv_guard", true);
        cbMadviseGuard.setOnCheckedChangeListener((btn, checked) -> enforceGuardSafetyLock(cbMadviseGuard, checked));
        swRow2.addView(cbThreadHelpers, thirdLp);
        swRow2.addView(cbMfdNoexec, thirdLp);
        swRow2.addView(cbMadviseGuard, thirdLp);
        box.addView(swRow2, btnLp);

        LinearLayout swRow3 = new LinearLayout(this);
        swRow3.setOrientation(LinearLayout.HORIZONTAL);
        cbAnonExec = makeSwitchBox("anon_exec", true);
        cbAnonExec.setOnCheckedChangeListener((btn, checked) -> enforceGuardSafetyLock(cbAnonExec, checked));
        btnPresetOn = makePillButton("All ON", Color.rgb(48, 86, 68), density);
        btnPresetOn.setOnClickListener(v -> setAllSwitches(true));
        btnPresetOff = makePillButton("Base OFF", Color.rgb(96, 66, 48), density);
        btnPresetOff.setOnClickListener(v -> setAllSwitches(false));
        LinearLayout.LayoutParams w1 = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.2f);
        LinearLayout.LayoutParams wBtn = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.9f);
        wBtn.leftMargin = (int) (4 * density);
        swRow3.addView(cbAnonExec, w1);
        swRow3.addView(btnPresetOn, wBtn);
        swRow3.addView(btnPresetOff, wBtn);
        box.addView(swRow3, btnLp);

        btnUnpack = makePillButton("0: Unpack Rootfs Only (Streamed, No Guest)", Color.rgb(46, 94, 78), density);
        btnUnpack.setOnClickListener(v -> unpackRootfsOnly());
        box.addView(btnUnpack, btnLp);

        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams halfLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);
        halfLp.rightMargin = (int) (5 * density);
        LinearLayout.LayoutParams halfLpR = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f);

        btnStage1a = makePillButton("1A: Dirs+Fork", Color.rgb(52, 62, 74), density);
        btnStage1a.setOnClickListener(v -> startStage("1a-dirs"));
        row1.addView(btnStage1a, halfLp);

        btnStage1b = makePillButton("1B: ELF Load", Color.rgb(52, 62, 74), density);
        btnStage1b.setOnClickListener(v -> startStage("1b-load"));
        row1.addView(btnStage1b, halfLpR);
        box.addView(row1, btnLp);

        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        btnStage1c = makePillButton("1C: Seccomp", Color.rgb(52, 62, 74), density);
        btnStage1c.setOnClickListener(v -> startStage("1c-seccomp"));
        row2.addView(btnStage1c, halfLp);

        btnStage1d = makePillButton("1D: Guest Jump", Color.rgb(52, 62, 74), density);
        btnStage1d.setOnClickListener(v -> startStage("1d-jump"));
        row2.addView(btnStage1d, halfLpR);
        box.addView(row2, btnLp);

        LinearLayout rowL12 = new LinearLayout(this);
        rowL12.setOrientation(LinearLayout.HORIZONTAL);
        btnL1 = makePillButton("L1: Static libc", Color.rgb(66, 78, 92), density);
        btnL1.setOnClickListener(v -> startStage("l1-static"));
        rowL12.addView(btnL1, halfLp);

        btnL2 = makePillButton("L2: linker64 Only", Color.rgb(66, 78, 92), density);
        btnL2.setOnClickListener(v -> startStage("l2-linker"));
        rowL12.addView(btnL2, halfLpR);
        box.addView(rowL12, btnLp);

        LinearLayout rowL3ab = new LinearLayout(this);
        rowL3ab.setOrientation(LinearLayout.HORIZONTAL);
        btnL3a = makePillButton("L3a: Big NORESERVE", Color.rgb(74, 68, 98), density);
        btnL3a.setOnClickListener(v -> startStage("l3a-noreserve"));
        rowL3ab.addView(btnL3a, halfLp);

        btnL3b = makePillButton("L3b: 1 File EXEC", Color.rgb(74, 68, 98), density);
        btnL3b.setOnClickListener(v -> startStage("l3b-file-exec"));
        rowL3ab.addView(btnL3b, halfLpR);
        box.addView(rowL3ab, btnLp);

        LinearLayout rowL3c4 = new LinearLayout(this);
        rowL3c4.setOrientation(LinearLayout.HORIZONTAL);
        btnL3c = makePillButton("L3c: Dyn Hello", Color.rgb(66, 78, 92), density);
        btnL3c.setOnClickListener(v -> startStage("l3c-dyn"));
        rowL3c4.addView(btnL3c, halfLp);

        btnL4 = makePillButton("L4: aconfigd plat-init", Color.rgb(66, 78, 92), density);
        btnL4.setOnClickListener(v -> startStage("l4-aconfigd"));
        rowL3c4.addView(btnL4, halfLpR);
        box.addView(rowL3c4, btnLp);

        LinearLayout rowSt12 = new LinearLayout(this);
        rowSt12.setOrientation(LinearLayout.HORIZONTAL);
        btnStage1 = makePillButton("1E: Full Runtime", Color.rgb(58, 54, 50), density);
        btnStage1.setOnClickListener(v -> startStage("runtime"));
        rowSt12.addView(btnStage1, halfLp);

        btnStage2 = makePillButton("2A: Core Services", Color.rgb(58, 54, 50), density);
        btnStage2.setOnClickListener(v -> startStage("services"));
        rowSt12.addView(btnStage2, halfLpR);
        box.addView(rowSt12, btnLp);

        LinearLayout rowSt2b3 = new LinearLayout(this);
        rowSt2b3.setOrientation(LinearLayout.HORIZONTAL);
        btnStage2b = makePillButton("2B: +SurfaceFlinger", Color.rgb(122, 64, 44), density);
        btnStage2b.setOnClickListener(v -> startStage("sf"));
        rowSt2b3.addView(btnStage2b, halfLp);

        btnStage3 = makePillButton("3: +Zygote & OS", Color.rgb(198, 47, 36), density);
        btnStage3.setOnClickListener(v -> startStage("display"));
        rowSt2b3.addView(btnStage3, halfLpR);
        box.addView(rowSt2b3, btnLp);

        btnStopPanel = makePillButton("Stop Now", Color.rgb(120, 38, 34), density);
        btnStopPanel.setOnClickListener(v -> stopContainer("Stopped"));
        box.addView(btnStopPanel, btnLp);

        logScroll = new ScrollView(this);
        GradientDrawable logBg = new GradientDrawable();
        logBg.setColor(Color.rgb(16, 15, 14));
        logBg.setCornerRadius(10 * density);
        logScroll.setBackground(logBg);
        int lpad = (int) (10 * density);
        logScroll.setPadding(lpad, lpad, lpad, lpad);

        logView = new TextView(this);
        logView.setTextColor(Color.rgb(206, 200, 190));
        logView.setTextSize(10.5f);
        logView.setTypeface(Typeface.MONOSPACE);
        logScroll.addView(logView);

        LinearLayout.LayoutParams scLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1.0f);
        scLp.topMargin = (int) (4 * density);
        box.addView(logScroll, scLp);

        return box;
    }

    private void refreshUiState() {
        runOnUiThread(() -> {
            boolean busy = running || extracting;
            if (btnUnpack != null) btnUnpack.setEnabled(!busy);
            if (btnStage1a != null) btnStage1a.setEnabled(!busy);
            if (btnStage1b != null) btnStage1b.setEnabled(!busy);
            if (btnStage1c != null) btnStage1c.setEnabled(!busy);
            if (btnStage1d != null) btnStage1d.setEnabled(!busy);
            if (btnL1 != null) btnL1.setEnabled(!busy);
            if (btnL2 != null) btnL2.setEnabled(!busy);
            if (btnL3a != null) btnL3a.setEnabled(!busy);
            if (btnL3b != null) btnL3b.setEnabled(!busy);
            if (btnL3c != null) btnL3c.setEnabled(!busy);
            if (btnL4 != null) btnL4.setEnabled(!busy);
            if (btnStage1 != null) btnStage1.setEnabled(!busy);
            if (btnStage2 != null) btnStage2.setEnabled(!busy);
            if (btnStage2b != null) btnStage2b.setEnabled(!busy);
            if (btnStage3 != null) btnStage3.setEnabled(!busy);
            if (btnPresetOn != null) btnPresetOn.setEnabled(!busy);
            if (btnPresetOff != null) btnPresetOff.setEnabled(!busy);
            if (cbVmaNoop != null) cbVmaNoop.setEnabled(!busy);
            if (cbTaggedNoop != null) cbTaggedNoop.setEnabled(!busy);
            if (cbAnonMmapFp != null) cbAnonMmapFp.setEnabled(!busy);
            if (cbThreadHelpers != null) cbThreadHelpers.setEnabled(!busy);
            if (cbMfdNoexec != null) cbMfdNoexec.setEnabled(!busy);
            if (cbMadviseGuard != null) cbMadviseGuard.setEnabled(!busy);
            if (cbAnonExec != null) cbAnonExec.setEnabled(!busy);
            if (btnStopPanel != null) btnStopPanel.setEnabled(running || extracting);
        });
    }

    private void setStatus(final String msg) {
        lastStatusText = msg;
        Log.i(TAG, msg);
        MainActivity act = activeActivity;
        if (act != null) {
            act.runOnUiThread(() -> {
                if (act.statusLabel != null) act.statusLabel.setText(msg);
            });
        }
    }

    private void setTelemetry(final String msg) {
        lastTelemetryText = msg;
        MainActivity act = activeActivity;
        if (act != null) {
            act.runOnUiThread(() -> {
                if (act.telemetryLabel != null) act.telemetryLabel.setText(msg);
            });
        }
    }

    private void appendLog(final String line) {
        final String snapshot;
        synchronized (logLines) {
            logLines.addLast(line);
            while (logLines.size() > 80) logLines.removeFirst();
            StringBuilder sb = new StringBuilder();
            for (String s : logLines) sb.append(s).append('\n');
            snapshot = sb.toString();
        }
        MainActivity act = activeActivity;
        if (act != null) {
            act.runOnUiThread(() -> {
                if (act.logView != null) act.logView.setText(snapshot);
                if (act.logScroll != null) {
                    act.logScroll.post(() -> act.logScroll.fullScroll(View.FOCUS_DOWN));
                }
            });
        }
    }

    private void showDisplayMode() {
        displayVisible = true;
        runOnUiThread(() -> {
            if (controlPanel != null) controlPanel.setVisibility(View.GONE);
            if (bottomNavBar != null) bottomNavBar.setVisibility(navCollapsed ? View.GONE : View.VISIBLE);
            if (collapsedNavBar != null) collapsedNavBar.setVisibility(navCollapsed ? View.VISIBLE : View.GONE);
            setFullscreenMode(true);
            if (displayFrame != null && displayFrame.getWidth() > 0 && displayFrame.getHeight() > 0) {
                updateSurfaceLayoutForContainer(displayFrame.getWidth(), displayFrame.getHeight());
            }
        });
    }

    private void showControlMode() {
        displayVisible = false;
        navCollapsed = false;
        runOnUiThread(() -> {
            setFullscreenMode(false);
            if (collapsedNavBar != null) collapsedNavBar.setVisibility(View.GONE);
            if (bottomNavBar != null) bottomNavBar.setVisibility(View.VISIBLE);
            if (controlPanel != null) controlPanel.setVisibility(View.VISIBLE);
        });
    }

    private static void deleteRecursive(File f) {
        if (f == null || (!f.exists() && !Files.isSymbolicLink(f.toPath()))) return;
        if (!Files.isSymbolicLink(f.toPath()) && f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File c : kids) deleteRecursive(c);
            }
        }
        f.delete();
    }

    /**
     * Separate Unpack-Only action:
     * - Streams assets/rootfs.tar.gz directly via RandomAccessFile (ZERO AssetManager 1.3 GB mmap!).
     * - Checks free space (>= 3.5 GB) before writing anything.
     * - Unpacks into rootfs.tmp, syncs files & dirs, atomically renames to rootfs, writes & syncs marker last.
     * - Never starts any guest process. Never silently deletes a valid rootfs.
     */
    private void unpackRootfsOnly() {
        final long mySession;
        synchronized (sessionLock) {
            if (running || extracting) return;
            extracting = true;
            stopRequested = false;
            mySession = ++sessionSeq;
            activeSessionId = mySession;
        }
        setKeepScreenAwake(true);
        refreshUiState();

        new Thread(() -> {
            try {
                File filesDir = getFilesDir();
                File rootfsDir = new File(filesDir, "rootfs");
                File tmpDir = new File(filesDir, "rootfs.tmp");
                File oldDir = new File(filesDir, "rootfs.old");

                syncTrace("unpack: about to check marker and APK entry");
                if (hasValidRootfsMarker(rootfsDir)) {
                    String msg = "Rootfs already unpacked and verified (" + stageMarker + " present). No action needed.";
                    syncTrace("unpack: already verified, skipping");
                    appendLog(msg);
                    setStatus("Rootfs already unpacked & verified.");
                    return;
                }

                String apkPath = getApplicationInfo().sourceDir;
                ZipEntrySpan span = findStoredZipEntry(apkPath, "assets/rootfs.tar.gz");
                if (span == null) {
                    String msg = "Refused: this APK is a Lite build (no assets/rootfs.tar.gz). "
                            + "Probes 1A-1D work without unpacking; install the Full APK to unpack for 1D-dyn/1E/Stage 2/Stage 3.";
                    syncTrace("unpack: refused (Lite APK, no assets/rootfs.tar.gz)");
                    appendLog(msg);
                    setStatus("Lite APK: no rootfs asset (1A-1D ready)");
                    return;
                }

                StatFs stat = new StatFs(filesDir.getAbsolutePath());
                long avail = stat.getAvailableBytes();
                syncTrace("unpack: free_bytes=" + avail + " required=" + MIN_FREE_BYTES_FOR_UNPACK
                        + " asset_len=" + span.length + " offset=" + span.dataOffset);
                if (avail < MIN_FREE_BYTES_FOR_UNPACK) {
                    String msg = "Refused: insufficient free space (" + (avail / (1024 * 1024))
                            + " MB free, need " + (MIN_FREE_BYTES_FOR_UNPACK / (1024 * 1024)) + " MB).";
                    syncTrace("unpack: refused insufficient free space");
                    appendLog(msg);
                    setStatus(msg);
                    return;
                }

                if (tmpDir.exists()) {
                    appendLog("Cleaning incomplete temporary directory rootfs.tmp...");
                    syncTrace("unpack: cleaning leftover rootfs.tmp");
                    deleteRecursive(tmpDir);
                }
                if (oldDir.exists()) {
                    appendLog("Cleaning previous backup directory rootfs.old...");
                    syncTrace("unpack: cleaning leftover rootfs.old");
                    deleteRecursive(oldDir);
                }

                setStatus("Unpacking rootfs (streamed, zero-mmap)...");
                appendLog("Streaming assets/rootfs.tar.gz (" + (span.length / (1024 * 1024))
                        + " MB) via RandomAccessFile (64 KB buffer, zero mmap) -> rootfs.tmp");
                syncTrace("unpack: about to stream tar.gz into rootfs.tmp");

                long count = extractTarGzStreamed(apkPath, span.dataOffset, span.length, tmpDir, mySession);
                if (!extracting || activeSessionId != mySession) {
                    syncTrace("unpack: cancelled by user during stream");
                    appendLog("Unpack cancelled by user (rootfs.tmp not committed).");
                    setStatus("Unpack cancelled.");
                    return;
                }

                setStatus("Syncing " + count + " unpacked files to flash...");
                syncTrace("unpack: extracted " + count + " files; about to sync filesystem");
                Process sp = new ProcessBuilder("/system/bin/sync").start();
                int syncCode = sp.waitFor();
                if (syncCode != 0) {
                    throw new IOException("/system/bin/sync exited with code " + syncCode);
                }
                fsyncDirectory(tmpDir);
                fsyncDirectory(filesDir);
                if (!extracting || activeSessionId != mySession) {
                    syncTrace("unpack: cancelled during sync; refusing commit");
                    appendLog("Unpack cancelled during sync (rootfs.tmp not committed).");
                    return;
                }
                syncTrace("unpack: sync complete; about to swap rootfs.tmp -> rootfs");

                boolean hadUnmarkedRootfs = rootfsDir.exists();
                if (hadUnmarkedRootfs) {
                    appendLog("Note: existing rootfs lacked " + stageMarker + " marker; moving to rootfs.old before atomic swap.");
                    syncTrace("unpack: moving unmarked rootfs -> rootfs.old");
                    if (!rootfsDir.renameTo(oldDir)) {
                        throw new IOException("Failed to move existing rootfs to rootfs.old");
                    }
                }

                if (!tmpDir.renameTo(rootfsDir)) {
                    if (hadUnmarkedRootfs && oldDir.exists()) oldDir.renameTo(rootfsDir);
                    throw new IOException("Atomic rename rootfs.tmp -> rootfs failed");
                }
                fsyncDirectory(filesDir);

                syncTrace("unpack: rename OK; about to write and fsync " + stageMarker);
                File marker = new File(rootfsDir, stageMarker);
                try (FileOutputStream fos = new FileOutputStream(marker, false)) {
                    String content = "v" + appVersionCode + "_arm64_files=" + count + "\n";
                    fos.write(content.getBytes(StandardCharsets.UTF_8));
                    fos.flush();
                    fos.getFD().sync();
                }
                fsyncDirectory(rootfsDir);
                fsyncDirectory(filesDir);

                if (oldDir.exists()) {
                    syncTrace("unpack: removing old backup rootfs.old");
                    deleteRecursive(oldDir);
                    fsyncDirectory(filesDir);
                }

                syncTrace("unpack: UNPACK_OK files=" + count + " (no guest started)");
                appendLog("UNPACK_OK: " + count + " files synced, gzip CRC verified, marker " + stageMarker + " committed. No guest started.");
                setStatus("Unpack complete (" + count + " files synced). Ready for 1D-dyn / 1E / Stage 2 / Stage 3.");
            } catch (Throwable t) {
                Log.e(TAG, "Unpack error", t);
                syncTrace("unpack: ERROR " + t.getMessage());
                appendLog("UNPACK ERROR: " + t.getMessage());
                setStatus("Unpack error: " + t.getMessage());
            } finally {
                synchronized (sessionLock) {
                    if (activeSessionId == mySession) {
                        extracting = false;
                        activeSessionId = 0;
                    }
                }
                setKeepScreenAwake(false);
                refreshUiState();
            }
        }, "smtrt-unpack-" + mySession).start();
    }

    private void stageNativeProbeBinary(File rootDir, String nativeLibName, String guestBinName) throws IOException {
        File binDir = new File(rootDir, "system/bin");
        if (!binDir.exists() && !binDir.mkdirs()) {
            throw new IOException("Failed to create " + binDir.getAbsolutePath());
        }
        File src = new File(getApplicationInfo().nativeLibraryDir, nativeLibName);
        File dst = new File(binDir, guestBinName);
        if (src.exists() && (!dst.exists() || dst.length() != src.length())) {
            syncTrace("stageProbe: copying " + nativeLibName + " -> " + dst.getName());
            try (FileInputStream in = new FileInputStream(src);
                 FileOutputStream out = new FileOutputStream(dst, false)) {
                byte[] buf = new byte[8192];
                int n;
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                out.flush();
                out.getFD().sync();
            }
            dst.setReadable(true, false);
            dst.setExecutable(true, false);
            fsyncDirectory(binDir);
        }
    }

    /**
     * Prepare a tiny self-contained scratch rootfs for 1A-1D & L1 probes so all five run
     * cleanly on a fresh install with ZERO 2.3 GB rootfs unpacking!
     */
    private File prepareTinyProbeRootfs() throws IOException {
        File probeRoot = new File(getFilesDir(), "probe_rootfs");
        stageNativeProbeBinary(probeRoot, "libsmtprobe.so", "probe-guest");
        stageNativeProbeBinary(probeRoot, "libsmtl1.so", "probe-l1-static");
        stageNativeProbeBinary(probeRoot, "libsmtl3a.so", "probe-l3a-noreserve");
        stageNativeProbeBinary(probeRoot, "libsmtl3b.so", "probe-l3b-file-exec");
        return probeRoot;
    }

    private void startStage(final String stage) {
        final boolean swVma = isSwitchOn(cbVmaNoop);
        final boolean swTag = isSwitchOn(cbTaggedNoop);
        final boolean swFp = isSwitchOn(cbAnonMmapFp);
        final boolean swTh = isSwitchOn(cbThreadHelpers);
        final boolean swMfd = isSwitchOn(cbMfdNoexec);
        final boolean swMadv = isSwitchOn(cbMadviseGuard) || !isSwitchOn(cbAnonExec);
        final boolean swAexec = isSwitchOn(cbAnonExec);
        final String swSummary = switchesSummary();

        final long mySession;
        synchronized (sessionLock) {
            if (running || extracting) return;
            running = true;
            stopRequested = false;
            displayVisible = false;
            mySession = ++sessionSeq;
            activeSessionId = mySession;
        }
        setKeepScreenAwake(true);
        if (Build.VERSION.SDK_INT >= 33 &&
                checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            try {
                requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, 101);
            } catch (Throwable ignored) {}
        }
        ContainerService.start(this, stage);
        refreshUiState();

        new Thread(() -> {
            try {
                syncTrace("stage=" + stage + " switches=[" + swSummary + "]: about to prepare");
                boolean isRootfsFreeProbe = stage.equals("1a-dirs") || stage.equals("1b-load")
                        || stage.equals("1c-seccomp") || stage.equals("1d-jump")
                        || stage.equals("l1-static") || stage.equals("l3a-noreserve")
                        || stage.equals("l3b-file-exec");
                File targetRootfs;
                if (isRootfsFreeProbe) {
                    syncTrace("stage=" + stage + ": preparing tiny rootfs-free probe dir");
                    targetRootfs = prepareTinyProbeRootfs();
                    appendLog("Probe " + stage + " [" + swSummary + "] using rootfs-free dir");
                } else {
                    File rootfsDir = new File(getFilesDir(), "rootfs");
                    if (!hasValidRootfsMarker(rootfsDir)) {
                        String msg = "Refused stage=" + stage + ": rootfs marker (" + stageMarker
                                + ") missing. Never auto-unpacking or deleting rootfs. Tap '0: Unpack Rootfs Only' first.";
                        syncTrace("stage=" + stage + ": refused (missing rootfs marker)");
                        appendLog(msg);
                        setStatus("Refused: unpack rootfs first (tap '0: Unpack Rootfs Only')");
                        return;
                    }
                    if (stage.equals("l2-linker")) {
                        stageNativeProbeBinary(rootfsDir, "libsmtl2.so", "probe-l2-linker");
                    } else if (stage.equals("l3c-dyn")) {
                        stageNativeProbeBinary(rootfsDir, "libsmtl3c.so", "probe-l3c-dyn");
                    }
                    targetRootfs = rootfsDir;
                }
                if (!running || activeSessionId != mySession) return;

                if ("display".equals(stage) || "sf".equals(stage)) {
                    syncTrace("stage=" + stage + ": about to start DisplayBridge");
                    if (!DisplayBridge.nativeStart(sockName, dispW, dispH)) {
                        throw new IOException("DisplayBridge.nativeStart failed");
                    }
                    mainHandler.postDelayed(frameWatcher, 250);
                }

                String smtrtPath = getApplicationInfo().nativeLibraryDir + "/libsmtrt.so";
                setStatus("Running stage=" + stage + "...");
                appendLog("Starting smtrt --stage " + stage + " switches=[" + swSummary + "]");
                syncTrace("stage=" + stage + " switches=[" + swSummary + "]: about to ProcessBuilder.start(" + smtrtPath + ")");

                ProcessBuilder pb = new ProcessBuilder(
                        smtrtPath,
                        "--rootfs", targetRootfs.getAbsolutePath(),
                        "--size", dispW + "x" + dispH,
                        "--dpi", String.valueOf(dispDpi),
                        "--stage", stage,
                        "--max-procs", String.valueOf(MAX_GUEST_PROCS),
                        "--max-rss-mb", String.valueOf(maxRssMb),
                        "--init"
                );
                Map<String, String> env = pb.environment();
                env.put("SMT_DISPLAY_SOCK", sockName);
                env.put("SMT_NOOP_PR_SET_VMA", swVma ? "1" : "0");
                env.put("SMT_NOOP_TAGGED_ADDR", swTag ? "1" : "0");
                env.put("SMT_FASTPATH_ANON_MMAP", swFp ? "1" : "0");
                env.put("SMT_THREAD_HELPERS", swTh ? "1" : "0");
                env.put("SMT_MFD_NOEXEC_SEAL", swMfd ? "1" : "0");
                env.put("SMT_GUARD_MADVISE", swMadv ? "1" : "0");
                env.put("SMT_ANON_EXEC_LOADER", swAexec ? "1" : "0");
                env.put("SMT_TZ", TimeZone.getDefault().getID());
                env.put("SMT_TRACE_FILE", traceFile.getAbsolutePath());
                pb.redirectErrorStream(true);
                Process proc = pb.start();
                synchronized (sessionLock) {
                    if (activeSessionId != mySession || !running) {
                        proc.destroyForcibly();
                        return;
                    }
                    containerProcess = proc;
                }
                syncTrace("stage=" + stage + ": ProcessBuilder.start returned, reading stdout");

                try (BufferedReader br = new BufferedReader(
                        new InputStreamReader(proc.getInputStream()))) {
                    String line;
                    while ((line = br.readLine()) != null) {
                        Log.i(TAG, "[guest] " + line);
                        if (line.contains("[smt-init] pgid=")) {
                            int idx = line.indexOf("pgid=") + 5;
                            int end = idx;
                            while (end < line.length() && Character.isDigit(line.charAt(end))) end++;
                            try {
                                int parsed = Integer.parseInt(line.substring(idx, end));
                                synchronized (sessionLock) {
                                    if (activeSessionId == mySession) containerPgid = parsed;
                                }
                            } catch (Exception ignored) {}
                        }
                        if (line.contains("[smt-watchdog]")) {
                            setTelemetry(line.substring(line.indexOf("[smt-watchdog]")));
                        }
                        if (line.contains("[smt-init]") || line.contains("[stage1]")
                                || line.contains("[probe]") || line.contains("[loader]")
                                || line.contains("[smtrt]") || line.contains("[smt-watchdog]")
                                || line.contains("[smtrt-peak") || line.contains("[smtrt-guard]")
                                || line.contains("STAGE_1D") || line.contains("L1_")
                                || line.contains("L2_") || line.contains("L3")
                                || line.contains("L4_") || line.contains("Found ")
                                || line.contains("FATAL") || line.contains("ERROR")
                                || line.contains("SmartisanLauncher")) {
                            appendLog(line);
                        }
                    }
                }
                int code = proc.waitFor();
                if (stopRequested || activeSessionId != mySession) {
                    syncTrace("stage=" + stage + ": stopped cleanly");
                    return;
                }
                syncTrace("stage=" + stage + ": exited code=" + code);
                appendLog("Stage '" + stage + "' exited with code " + code);
                setStatus("Stage '" + stage + "' exited (code " + code + ")");
            } catch (Throwable t) {
                if (stopRequested || activeSessionId != mySession) {
                    syncTrace("stage=" + stage + ": stopped cleanly");
                    return;
                }
                Log.e(TAG, "Container error", t);
                syncTrace("stage=" + stage + ": ERROR " + t.getMessage());
                appendLog("ERROR: " + t.getMessage());
                setStatus("Error: " + t.getMessage());
            } finally {
                stopContainerForSession(mySession, null);
            }
        }, "smtrt-" + stage + "-" + mySession).start();
    }

    private void stopContainer(String reason) {
        stopContainerForSession(0L, reason);
    }

    private void stopContainerForSession(long expectedSession, String reason) {
        int pgid;
        Process proc;
        synchronized (sessionLock) {
            if (expectedSession != 0L && activeSessionId != expectedSession) {
                return; // A newer session is already active; never touch it!
            }
            if (expectedSession == 0L) {
                stopRequested = true;
            }
            activeSessionId = 0;
            pgid = containerPgid;
            containerPgid = 0;
            proc = containerProcess;
            containerProcess = null;
            running = false;
            extracting = false;
        }
        mainHandler.removeCallbacks(frameWatcher);

        if (pgid > 1) {
            DisplayBridge.nativeKillProcessGroup(pgid);
        }
        if (proc != null) {
            proc.destroyForcibly();
        }
        DisplayBridge.nativeStop();
        ContainerService.stop(this);
        setKeepScreenAwake(false);
        showControlMode();
        setTelemetry(defaultTelemetry);
        if (reason != null) {
            syncTrace("stopContainer: " + reason);
            setStatus(reason);
            appendLog(reason);
        }
        refreshUiState();
    }

    // --- Pure RandomAccessFile ZIP Central Directory parser (ZERO AssetManager / ZERO mmap!) ---

    private static final class ZipEntrySpan {
        final long dataOffset;
        final long length;
        ZipEntrySpan(long dataOffset, long length) {
            this.dataOffset = dataOffset;
            this.length = length;
        }
    }

    private static int readU16LE(byte[] b, int off) {
        return (b[off] & 0xff) | ((b[off + 1] & 0xff) << 8);
    }

    private static long readU32LE(byte[] b, int off) {
        return (b[off] & 0xffL)
                | ((b[off + 1] & 0xffL) << 8)
                | ((b[off + 2] & 0xffL) << 16)
                | ((b[off + 3] & 0xffL) << 24);
    }

    private static long readU64LE(byte[] b, int off) {
        return readU32LE(b, off) | (readU32LE(b, off + 4) << 32);
    }

    /**
     * Locate a STORED entry inside an APK using only RandomAccessFile seeks/reads (supports ZIP64).
     * Never invokes AssetManager or mmap, avoiding 1.3 GB virtual/PSS growth.
     */
    private static ZipEntrySpan findStoredZipEntry(String zipPath, String targetName) {
        try (RandomAccessFile raf = new RandomAccessFile(zipPath, "r")) {
            long fileLen = raf.length();
            if (fileLen < 22) return null;
            int searchLen = (int) Math.min(fileLen, 65557L);
            byte[] tail = new byte[searchLen];
            raf.seek(fileLen - searchLen);
            raf.readFully(tail);

            int eocdPos = -1;
            for (int i = searchLen - 22; i >= 0; --i) {
                if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
                    eocdPos = i;
                    break;
                }
            }
            if (eocdPos < 0) return null;

            long cdEntries = readU16LE(tail, eocdPos + 10);
            long cdSize = readU32LE(tail, eocdPos + 12);
            long cdOffset = readU32LE(tail, eocdPos + 16);

            // Check for ZIP64 EOCD locator right before EOCD (20 bytes).
            long eocdFileOff = (fileLen - searchLen) + eocdPos;
            if (eocdFileOff >= 20 && (cdOffset == 0xffffffffL || cdSize == 0xffffffffL || cdEntries == 0xffffL)) {
                byte[] loc = new byte[20];
                raf.seek(eocdFileOff - 20);
                raf.readFully(loc);
                if (readU32LE(loc, 0) == 0x07064b50L) {
                    long z64Off = readU64LE(loc, 8);
                    byte[] z64 = new byte[56];
                    raf.seek(z64Off);
                    raf.readFully(z64);
                    if (readU32LE(z64, 0) == 0x06064b50L) {
                        cdEntries = readU64LE(z64, 32);
                        cdSize = readU64LE(z64, 40);
                        cdOffset = readU64LE(z64, 48);
                    }
                }
            }

            long pos = cdOffset;
            long cdEnd = cdOffset + cdSize;
            byte[] hdr = new byte[46];
            for (long i = 0; i < cdEntries && pos + 46 <= cdEnd; ++i) {
                raf.seek(pos);
                raf.readFully(hdr);
                if (readU32LE(hdr, 0) != 0x02014b50L) break;
                int method = readU16LE(hdr, 10);
                long compSize = readU32LE(hdr, 20);
                long uncompSize = readU32LE(hdr, 24);
                int nameLen = readU16LE(hdr, 28);
                int extraLen = readU16LE(hdr, 30);
                int commentLen = readU16LE(hdr, 32);
                long localOff = readU32LE(hdr, 42);

                byte[] nameBytes = new byte[nameLen];
                raf.readFully(nameBytes);
                String name = new String(nameBytes, StandardCharsets.UTF_8);

                if (targetName.equals(name)) {
                    if (method != 0) return null; // Must be STORED (uncompressed)
                    if (extraLen > 0) {
                        byte[] extra = new byte[extraLen];
                        raf.readFully(extra);
                        int ep = 0;
                        while (ep + 4 <= extraLen) {
                            int eid = readU16LE(extra, ep);
                            int esz = readU16LE(extra, ep + 2);
                            ep += 4;
                            if (eid == 0x0001 && ep + esz <= extraLen) {
                                int p = ep;
                                if (uncompSize == 0xffffffffL && p + 8 <= ep + esz) { uncompSize = readU64LE(extra, p); p += 8; }
                                if (compSize == 0xffffffffL && p + 8 <= ep + esz) { compSize = readU64LE(extra, p); p += 8; }
                                if (localOff == 0xffffffffL && p + 8 <= ep + esz) { localOff = readU64LE(extra, p); }
                                break;
                            }
                            ep += esz;
                        }
                    }
                    // Read local file header (30 bytes) to find exact data start offset.
                    byte[] lfh = new byte[30];
                    raf.seek(localOff);
                    raf.readFully(lfh);
                    if (readU32LE(lfh, 0) != 0x04034b50L) return null;
                    int lNameLen = readU16LE(lfh, 26);
                    int lExtraLen = readU16LE(lfh, 28);
                    long dataOff = localOff + 30L + lNameLen + lExtraLen;
                    return new ZipEntrySpan(dataOff, compSize);
                }
                pos += 46L + nameLen + extraLen + commentLen;
            }
        } catch (Throwable t) {
            Log.w(TAG, "findStoredZipEntry failed: " + t.getMessage());
        }
        return null;
    }

    private static final class BoundedRafInputStream extends InputStream {
        private final RandomAccessFile raf;
        private long remaining;

        BoundedRafInputStream(RandomAccessFile raf, long startOffset, long length) throws IOException {
            this.raf = raf;
            this.remaining = length;
            this.raf.seek(startOffset);
        }

        @Override
        public int read() throws IOException {
            if (remaining <= 0) return -1;
            int b = raf.read();
            if (b >= 0) remaining--;
            return b;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            if (remaining <= 0) return -1;
            int toRead = (int) Math.min(len, remaining);
            int n = raf.read(b, off, toRead);
            if (n > 0) remaining -= n;
            return n;
        }
    }

    private long extractTarGzStreamed(String apkPath, long startOffset, long length, File destDir, long mySession) throws Exception {
        if (!destDir.exists() && !destDir.mkdirs()) {
            throw new IOException("Failed to create " + destDir.getAbsolutePath());
        }
        long extractedFiles = 0;
        long lastUiMs = 0;
        try (RandomAccessFile raf = new RandomAccessFile(apkPath, "r");
             InputStream bounded = new BoundedRafInputStream(raf, startOffset, length);
             GZIPInputStream gz = new GZIPInputStream(bounded, 65536)) {
            byte[] hdr = new byte[512];
            byte[] buf = new byte[65536];
            String pendingLongName = null;
            String pendingLongLink = null;

            while (extracting && activeSessionId == mySession && readFully(gz, hdr, 512)) {
                boolean allZero = true;
                for (int i = 0; i < 512; ++i) {
                    if (hdr[i] != 0) { allZero = false; break; }
                }
                if (allZero) break;

                String name = parseString(hdr, 0, 100);
                String prefix = parseString(hdr, 345, 155);
                if (!prefix.isEmpty()) name = prefix + "/" + name;
                int mode = (int) parseOctal(hdr, 100, 8);
                long size = parseOctal(hdr, 124, 12);
                byte type = hdr[156];
                String linkName = parseString(hdr, 157, 100);

                if (type == 'L' || type == 'K') {
                    byte[] data = new byte[(int) size];
                    if (!readFully(gz, data, (int) size)) throw new IOException("Truncated tar long-name");
                    skipPadding(gz, size);
                    int end = data.length;
                    while (end > 0 && data[end - 1] == 0) end--;
                    String str = new String(data, 0, end, StandardCharsets.UTF_8);
                    if (type == 'L') pendingLongName = str;
                    else pendingLongLink = str;
                    continue;
                }

                if (pendingLongName != null) { name = pendingLongName; pendingLongName = null; }
                if (pendingLongLink != null) { linkName = pendingLongLink; pendingLongLink = null; }

                if (name.startsWith("./")) name = name.substring(2);
                if (name.startsWith("/")) name = name.substring(1);
                if (name.isEmpty() || name.contains("..")) {
                    skipBytes(gz, size);
                    skipPadding(gz, size);
                    continue;
                }

                File out = new File(destDir, name);
                if (type == '5') {
                    out.mkdirs();
                } else if (type == '2') {
                    File parent = out.getParentFile();
                    if (parent != null) parent.mkdirs();
                    if (out.exists() || Files.isSymbolicLink(out.toPath())) out.delete();
                    Files.createSymbolicLink(out.toPath(), Paths.get(linkName));
                } else if (type == '0' || type == 0) {
                    File parent = out.getParentFile();
                    if (parent != null) parent.mkdirs();
                    if (out.exists() || Files.isSymbolicLink(out.toPath())) out.delete();
                    try (FileOutputStream fos = new FileOutputStream(out)) {
                        long rem = size;
                        while (rem > 0) {
                            int chunk = (int) Math.min(buf.length, rem);
                            int n = gz.read(buf, 0, chunk);
                            if (n <= 0) throw new IOException("Truncated tar entry: " + name);
                            fos.write(buf, 0, n);
                            rem -= n;
                        }
                    }
                    out.setReadable(true, false);
                    if ((mode & 0111) != 0) out.setExecutable(true, false);
                    extractedFiles++;
                    long now = System.currentTimeMillis();
                    if (now - lastUiMs > 500) {
                        lastUiMs = now;
                        final long count = extractedFiles;
                        setStatus("Unpacking rootfs (streamed): " + count + " files...");
                    }
                    if (extractedFiles % 2000 == 0) {
                        syncTrace("unpack: progress files=" + extractedFiles);
                    }
                } else {
                    skipBytes(gz, size);
                }
                skipPadding(gz, size);
            }
            // Drain to true GZIP EOF so GZIPInputStream verifies the full CRC32 + ISIZE trailer!
            if (extracting && activeSessionId == mySession) {
                while (gz.read(buf, 0, buf.length) != -1) {}
            }
        }
        return extractedFiles;
    }

    private static final class ContainerEmblemView extends View {
        private final Paint bgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint fgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF rect = new RectF();

        ContainerEmblemView(MainActivity ctx) {
            super(ctx);
            bgPaint.setColor(Color.rgb(35, 42, 52));
            strokePaint.setColor(Color.rgb(244, 246, 248));
            strokePaint.setStyle(Paint.Style.STROKE);
            fgPaint.setColor(Color.rgb(244, 246, 248));
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth();
            float h = getHeight();
            float r = Math.min(w, h) * 0.22f;
            rect.set(0, 0, w, h);
            canvas.drawRoundRect(rect, r, r, bgPaint);

            float u = Math.min(w, h) / 108f;
            strokePaint.setStrokeWidth(4.0f * u);
            rect.set(24 * u, 24 * u, 84 * u, 84 * u);
            canvas.drawRoundRect(rect, 10 * u, 10 * u, strokePaint);

            strokePaint.setStrokeWidth(3.0f * u);
            rect.set(38 * u, 38 * u, 70 * u, 70 * u);
            canvas.drawRoundRect(rect, 6 * u, 6 * u, strokePaint);

            rect.set(48 * u, 48 * u, 60 * u, 60 * u);
            canvas.drawRoundRect(rect, 3 * u, 3 * u, fgPaint);
        }
    }

    private boolean handleTouch(View v, MotionEvent ev) {
        if (!displayVisible) return false;
        int vw = Math.max(1, v.getWidth());
        int vh = Math.max(1, v.getHeight());
        int action = ev.getActionMasked();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                int idx = ev.getActionIndex();
                int pid = ev.getPointerId(idx);
                int x = Math.max(0, Math.min(dispW - 1, (int) (ev.getX(idx) * dispW / vw)));
                int y = Math.max(0, Math.min(dispH - 1, (int) (ev.getY(idx) * dispH / vh)));
                DisplayBridge.nativeSendInput(DisplayBridge.INPUT_TOUCH_DOWN, x, y, pid);
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                int count = ev.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    int pid = ev.getPointerId(i);
                    int x = Math.max(0, Math.min(dispW - 1, (int) (ev.getX(i) * dispW / vw)));
                    int y = Math.max(0, Math.min(dispH - 1, (int) (ev.getY(i) * dispH / vh)));
                    DisplayBridge.nativeSendInput(DisplayBridge.INPUT_TOUCH_MOVE, x, y, pid);
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                int idx = ev.getActionIndex();
                int pid = ev.getPointerId(idx);
                int x = Math.max(0, Math.min(dispW - 1, (int) (ev.getX(idx) * dispW / vw)));
                int y = Math.max(0, Math.min(dispH - 1, (int) (ev.getY(idx) * dispH / vh)));
                DisplayBridge.nativeSendInput(DisplayBridge.INPUT_TOUCH_UP, x, y, pid);
                break;
            }
            case MotionEvent.ACTION_CANCEL: {
                int count = ev.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    DisplayBridge.nativeSendInput(DisplayBridge.INPUT_TOUCH_UP, 0, 0, ev.getPointerId(i));
                }
                break;
            }
            default:
                break;
        }
        return true;
    }

    private static boolean readFully(InputStream in, byte[] dst, int len) throws Exception {
        int off = 0;
        while (off < len) {
            int n = in.read(dst, off, len - off);
            if (n < 0) return false;
            off += n;
        }
        return true;
    }

    private static void skipBytes(InputStream in, long n) throws Exception {
        byte[] tmp = new byte[4096];
        long rem = n;
        while (rem > 0) {
            int r = in.read(tmp, 0, (int) Math.min(tmp.length, rem));
            if (r <= 0) break;
            rem -= r;
        }
    }

    private static void skipPadding(InputStream in, long size) throws Exception {
        long pad = (512 - (size % 512)) % 512;
        if (pad > 0) skipBytes(in, pad);
    }

    private static String parseString(byte[] buf, int off, int len) {
        int end = off;
        while (end < off + len && buf[end] != 0) end++;
        return new String(buf, off, end - off);
    }

    private static long parseOctal(byte[] buf, int off, int len) {
        long val = 0;
        for (int i = off; i < off + len; ++i) {
            byte b = buf[i];
            if (b == 0 || b == ' ') {
                if (val > 0) break;
                continue;
            }
            if (b >= '0' && b <= '7') val = (val << 3) | (b - '0');
        }
        return val;
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        DisplayBridge.nativeSetSurface(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        DisplayMetrics dm = getResources().getDisplayMetrics();
        if (!running) {
            int prevW = dispW, prevH = dispH;
            computeGuestGeometry(width, height, dm.densityDpi);
            if (readyLogged && (dispW != prevW || dispH != prevH)) {
                appendLog("Display geometry synced: " + dispW + "x" + dispH + "@" + dispDpi + "dpi");
            }
        }
        DisplayBridge.nativeSetSurface(holder.getSurface());
        DisplayBridge.nativeResize(dispW, dispH);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        // Detach picture ONLY; keep the guest running under ContainerService!
        DisplayBridge.nativeSetSurface(null);
    }

    @Override
    public void onConfigurationChanged(Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        if (getWindow() != null && getWindow().getDecorView() != null) {
            getWindow().getDecorView().requestApplyInsets();
        }
        if (displayFrame != null) {
            displayFrame.post(() -> {
                int fw = displayFrame.getWidth();
                int fh = displayFrame.getHeight();
                if (fw > 0 && fh > 0) {
                    if (!running) {
                        int availW = Math.max(1, fw - displayFrame.getPaddingLeft() - displayFrame.getPaddingRight());
                        int availH = Math.max(1, fh - displayFrame.getPaddingTop() - displayFrame.getPaddingBottom());
                        computeGuestGeometry(availW, availH, getResources().getDisplayMetrics().densityDpi);
                    }
                    updateSurfaceLayoutForContainer(fw, fh);
                    if (running) {
                        syncTrace("onConfigurationChanged: frame=" + fw + "x" + fh
                                + " guest=" + dispW + "x" + dispH + "@" + dispDpi
                                + " surface=" + surfaceView.getWidth() + "x" + surfaceView.getHeight());
                    }
                }
            });
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (running && displayVisible) {
            showDisplayMode();
            if (surfaceView != null && surfaceView.getHolder().getSurface() != null
                    && surfaceView.getHolder().getSurface().isValid()) {
                DisplayBridge.nativeSetSurface(surfaceView.getHolder().getSurface());
            }
        }
    }

    @Override
    protected void onStop() {
        super.onStop();
        // Keep the guest running under the visible Foreground Service (ContainerService)
        // when the user switches to host Home / other apps or turns the screen off!
        // Only release wake lock; surfaceDestroyed() detaches the host surface cleanly.
        if (running) {
            setKeepScreenAwake(false);
            syncTrace("onStop: detached display (guest kept alive under ContainerService)");
        }
    }

    private static void stopContainerHeadless(android.content.Context appCtx, String reason) {
        int pgid;
        Process proc;
        synchronized (sessionLock) {
            stopRequested = true;
            activeSessionId = 0;
            pgid = containerPgid;
            containerPgid = 0;
            proc = containerProcess;
            containerProcess = null;
            running = false;
            extracting = false;
            displayVisible = false;
        }
        if (pgid > 1) DisplayBridge.nativeKillProcessGroup(pgid);
        if (proc != null) proc.destroyForcibly();
        DisplayBridge.nativeStop();
        ContainerService.stop(appCtx);
        if (reason != null) lastStatusText = reason;
    }

    @Override
    public void onBackPressed() {
        if (running) {
            // Leave cleanly to host Home WITHOUT stopping Smartisan OS (guest stays alive
            // under ContainerService with its visible Stop button; only Stop ends the guest).
            moveTaskToBack(true);
        } else if (extracting) {
            stopContainer("Stopped");
        } else {
            super.onBackPressed();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (activeActivity == this) activeActivity = null;
        if (isFinishing()) {
            stopContainer("Stopped");
        }
    }
}
