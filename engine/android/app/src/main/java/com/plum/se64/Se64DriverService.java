package com.plum.se64;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.os.Process;
import android.util.Log;

/** Foreground service held while the SE64 driver runs: keeps the process
 * foreground (the activity already applies FLAG_KEEP_SCREEN_ON to its
 * window) and holds a PARTIAL wake lock so the driver keeps running if the
 * screen is turned off manually. The native shell starts it via
 * Se64Activity.driverStarted() and stops it via Se64Activity.driverExit(). */
public class Se64DriverService extends Service {
    private static final String TAG = "se64";
    private static final String CHANNEL_ID = "se64-driver";
    private static final int NOTIFICATION_ID = 0x5e64;
    private PowerManager.WakeLock wake;

    @Override
    public void onCreate() {
        super.onCreate();
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                    "SE64 driver", NotificationManager.IMPORTANCE_LOW);
            channel.setShowBadge(false);
            nm.createNotificationChannel(channel);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        Intent returnToGame = new Intent(this, Se64Activity.class)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent returnIntent = PendingIntent.getActivity(this, 0, returnToGame,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder builder = new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle("Skyrim SE is running")
                .setContentText("Loading continues in the background. Tap to return to the game.")
                .setContentIntent(returnIntent)
                .setOngoing(true);
        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIFICATION_ID, builder.build(),
                    android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        } else {
            startForeground(NOTIFICATION_ID, builder.build());
        }
        try {
            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (pm != null && (wake == null || !wake.isHeld())) {
                wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "se64:driver");
                wake.acquire();
            }
        } catch (Exception e) {
            Log.w(TAG, "driver wake lock unavailable: " + e);
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        Log.i(TAG, "task removed from Recents: stopping driver service and game process");
        if (wake != null) {
            try { wake.release(); } catch (Exception ignore) {}
            wake = null;
        }
        try {
            stopForeground(STOP_FOREGROUND_REMOVE);
        } catch (Throwable ignore) {}
        try {
            stopSelf();
        } catch (Throwable ignore) {}
        Se64Activity.requestCleanShutdown();
        super.onTaskRemoved(rootIntent);
        Process.killProcess(Process.myPid());
    }

    @Override
    public void onDestroy() {
        if (wake != null) {
            try { wake.release(); } catch (Exception ignore) {}
            wake = null;
        }
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    public static void start(Context context) {
        Context app = context.getApplicationContext();
        app.startForegroundService(new Intent(app, Se64DriverService.class));
    }

    public static void stop(Context context) {
        Context app = context.getApplicationContext();
        try {
            app.stopService(new Intent(app, Se64DriverService.class));
        } catch (Exception e) {
            Log.w(TAG, "driver foreground service stop failed: " + e);
        }
    }
}
