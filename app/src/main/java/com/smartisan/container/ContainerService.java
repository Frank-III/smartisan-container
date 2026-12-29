package com.smartisan.container;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

/**
 * Visible Foreground Service keeping the Smartisan OS container alive when the user
 * switches away to host Home / other apps or turns the screen off, with a persistent
 * Stop action button in the notification shade.
 *
 * Only explicit Stop (in-app Stop button, notification Stop action, or swiping the task
 * away from Recents) or the host OS killing our process terminates the guest tree.
 */
public final class ContainerService extends Service {
    private static final String TAG = "SmartisanContainer";
    public static final String CHANNEL_ID = "smartisan_container_running";
    public static final int NOTIF_ID = 1001;
    public static final String ACTION_START = "com.smartisan.container.ACTION_START";
    public static final String ACTION_STOP = "com.smartisan.container.ACTION_STOP";

    public interface StopCallback {
        void onStopRequestedFromService(String reason);
    }

    private static volatile StopCallback stopCallback;
    private static volatile boolean serviceRunning = false;

    public static void setStopCallback(StopCallback cb) {
        stopCallback = cb;
    }

    public static boolean isServiceRunning() {
        return serviceRunning;
    }

    public static void start(Context ctx, String stage) {
        Intent i = new Intent(ctx, ContainerService.class);
        i.setAction(ACTION_START);
        i.putExtra("stage", stage);
        try {
            ctx.startForegroundService(i);
        } catch (Throwable t) {
            Log.w(TAG, "startForegroundService failed: " + t.getMessage());
            try {
                ctx.startService(i);
            } catch (Throwable ignored) {}
        }
    }

    public static void stop(Context ctx) {
        try {
            ctx.stopService(new Intent(ctx, ContainerService.class));
        } catch (Throwable ignored) {}
    }

    @Override
    public void onCreate() {
        super.onCreate();
        ensureNotificationChannel();
    }

    private void ensureNotificationChannel() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm == null) return;
        NotificationChannel ch = new NotificationChannel(
                CHANNEL_ID,
                "Smartisan OS Container",
                NotificationManager.IMPORTANCE_LOW);
        ch.setDescription("Keeps Smartisan OS running while you switch apps, with a Stop button.");
        ch.setShowBadge(false);
        nm.createNotificationChannel(ch);
    }

    private Notification buildNotification(String stage) {
        Intent openIntent = new Intent(this, MainActivity.class);
        openIntent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
        PendingIntent openPi = PendingIntent.getActivity(
                this, 1, openIntent,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        Intent stopIntent = new Intent(this, ContainerService.class);
        stopIntent.setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(
                this, 2, stopIntent,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        String subtitle = "display".equals(stage)
                ? "Tap to return · Use Stop to end Smartisan OS"
                : "Running stage=" + stage + " · Tap to return";

        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle("Smartisan OS running")
                .setContentText(subtitle)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setContentIntent(openPi)
                .addAction(new Notification.Action.Builder(
                        null, "Stop", stopPi).build())
                .build();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = (intent != null) ? intent.getAction() : null;
        if (ACTION_STOP.equals(action)) {
            Log.i(TAG, "ContainerService: Stop tapped in notification");
            StopCallback cb = stopCallback;
            if (cb != null) {
                cb.onStopRequestedFromService("Stopped from notification");
            }
            stopForeground(STOP_FOREGROUND_REMOVE);
            serviceRunning = false;
            stopSelf();
            return START_NOT_STICKY;
        }
        String stage = (intent != null && intent.getStringExtra("stage") != null)
                ? intent.getStringExtra("stage") : "display";
        Notification notif = buildNotification(stage);
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIF_ID, notif);
            }
            serviceRunning = true;
        } catch (Throwable t) {
            Log.e(TAG, "startForeground failed: " + t.getMessage());
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        super.onTaskRemoved(rootIntent);
        Log.i(TAG, "ContainerService: host task swiped away -> stopping container cleanly");
        StopCallback cb = stopCallback;
        if (cb != null) {
            cb.onStopRequestedFromService("Stopped (task removed)");
        }
        stopForeground(STOP_FOREGROUND_REMOVE);
        serviceRunning = false;
        stopSelf();
    }

    @Override
    public void onDestroy() {
        serviceRunning = false;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
