package com.smartisan.container;

import android.view.Surface;

public final class DisplayBridge {
    static {
        System.loadLibrary("smtbridge");
    }

    public static final int INPUT_TOUCH_DOWN = 1;
    public static final int INPUT_TOUCH_MOVE = 2;
    public static final int INPUT_TOUCH_UP = 3;
    public static final int INPUT_KEY_BACK = 10;
    public static final int INPUT_KEY_HOME = 11;
    public static final int INPUT_KEY_RECENTS = 12;

    public static native boolean nativeStart(String sockName, int width, int height);
    public static native void nativeSetSurface(Surface surface);
    public static native void nativeResize(int width, int height);
    public static native void nativeSendInput(int type, int x, int y, int param);
    public static native long nativeGetFrameCount();
    public static native void nativeKillProcessGroup(int pgid);
    public static native void nativeStop();
}
