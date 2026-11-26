package net.drawpile.android;

import android.app.Activity;
import android.app.KeyguardManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.graphics.PixelFormat;
import android.media.Image;
import android.media.ImageReader;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

public class McpForegroundService extends Service {
    private static final String TAG = "DrawpileMCP";
    private static final String CHANNEL_ID = "drawpile_mcp_channel";
    private static final int NOTIF_ID = 9877;

    public static final String ACTION_START = "net.drawpile.android.action.START_MCP_FGS";
    public static final String ACTION_STOP = "net.drawpile.android.action.STOP_MCP_FGS";
    public static final String EXTRA_PORT = "port";

    private static volatile boolean sRunning = false;
    private static volatile long sLastUnlockMs = 0L;
    private static PowerManager.WakeLock sWakeLock = null;
    private static final Map<Integer, ImageReader> sHeadlessReaders = new HashMap<Integer, ImageReader>();
    private static final Handler sMainHandler = new Handler(Looper.getMainLooper());

    private BroadcastReceiver mScreenReceiver = null;
    private final Handler mMainHandler = sMainHandler;
    private final Runnable mHeartbeatRunnable = new Runnable() {
        @Override
        public void run() {
            if (!sRunning) return;
            if (!isScreenReadyForView(McpForegroundService.this)) {
                ensureQtStarted();
            }
            mMainHandler.postDelayed(this, 3000L);
        }
    };

    public static Context getAppContext() {
        return McpApplication.getAppContext();
    }

    public static boolean isRunning() {
        return sRunning;
    }

    public static long getLastUnlockMs() {
        return sLastUnlockMs;
    }

    public static synchronized boolean isWakeLockHeld() {
        return sWakeLock != null && sWakeLock.isHeld();
    }

    private static PowerManager.WakeLock getOrCreateWakeLock(Context ctx) {
        if (sWakeLock == null && ctx != null) {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            PowerManager pm = (PowerManager) appCtx.getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                sWakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "net.drawpile:DrawpileMcpBridge");
                sWakeLock.setReferenceCounted(false);
            }
        }
        return sWakeLock;
    }

    public static synchronized void acquirePersistentWakeLock(Context ctx) {
        if (ctx == null) return;
        try {
            PowerManager.WakeLock wl = getOrCreateWakeLock(ctx);
            if (wl != null && !wl.isHeld()) {
                wl.acquire();
                Log.i(TAG, "Acquired continuous PARTIAL_WAKE_LOCK for lockscreen/background MCP");
            }
        } catch (Throwable t) {
            Log.w(TAG, "acquirePersistentWakeLock failed: " + t.getMessage());
        }
    }

    public static synchronized void touchWakeLock(Context ctx, long durationMs) {
        if (ctx == null) return;
        if (sRunning) {
            acquirePersistentWakeLock(ctx);
            return;
        }
        if (durationMs <= 0) return;
        try {
            PowerManager.WakeLock wl = getOrCreateWakeLock(ctx);
            if (wl != null) {
                wl.acquire(durationMs);
            }
        } catch (Throwable t) {
            Log.w(TAG, "touchWakeLock failed: " + t.getMessage());
        }
    }

    public static synchronized void releaseWakeLock() {
        try {
            if (sWakeLock != null && sWakeLock.isHeld()) {
                sWakeLock.release();
            }
        } catch (Throwable t) {
            Log.w(TAG, "releaseWakeLock failed: " + t.getMessage());
        }
    }

    public static boolean isScreenInteractive(Context ctx) {
        if (ctx == null) return true;
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            PowerManager pm = (PowerManager) appCtx.getSystemService(Context.POWER_SERVICE);
            if (pm == null) return true;
            return pm.isInteractive();
        } catch (Throwable t) {
            return true;
        }
    }

    public static boolean isDeviceLocked(Context ctx) {
        if (ctx == null) return false;
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            KeyguardManager km = (KeyguardManager) appCtx.getSystemService(Context.KEYGUARD_SERVICE);
            if (km == null) return false;
            return km.isKeyguardLocked();
        } catch (Throwable t) {
            return false;
        }
    }

    public static boolean isScreenReadyForView(Context ctx) {
        return isScreenInteractive(ctx) && !isDeviceLocked(ctx);
    }

    public static boolean isBatteryOptimizationIgnored(Context ctx) {
        if (ctx == null || Build.VERSION.SDK_INT < 23) return true;
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            PowerManager pm = (PowerManager) appCtx.getSystemService(Context.POWER_SERVICE);
            return pm == null || pm.isIgnoringBatteryOptimizations(appCtx.getPackageName());
        } catch (Throwable t) {
            return true;
        }
    }

    public static boolean requestIgnoreBatteryOptimizations(Context ctx) {
        if (ctx == null || Build.VERSION.SDK_INT < 23) return true;
        if (isBatteryOptimizationIgnored(ctx)) return true;
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            Intent intent = new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS);
            intent.setData(Uri.parse("package:" + appCtx.getPackageName()));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            appCtx.startActivity(intent);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "requestIgnoreBatteryOptimizations failed: " + t.getMessage());
            return false;
        }
    }

    private static View findQtLayout(View root) {
        if (root == null) return null;
        if ("org.qtproject.qt5.android.QtLayout".equals(root.getClass().getName())) {
            return root;
        }
        if (root instanceof ViewGroup) {
            ViewGroup vg = (ViewGroup) root;
            for (int i = 0; i < vg.getChildCount(); i++) {
                View found = findQtLayout(vg.getChildAt(i));
                if (found != null) return found;
            }
        }
        return null;
    }

    private static void supplyHeadlessSurfacesLocked(Activity act, Class<?> qtNativeCls) {
        if (act == null || isScreenReadyForView(act)) return;
        try {
            Object delegate = qtNativeCls.getMethod("activityDelegate").invoke(null);
            if (delegate == null) return;
            Field sf = delegate.getClass().getDeclaredField("m_surfaces");
            sf.setAccessible(true);
            Map<?, ?> surfaces = (Map<?, ?>) sf.get(delegate);
            if (surfaces == null || surfaces.isEmpty()) return;

            Method setSurface = qtNativeCls.getDeclaredMethod(
                "setSurface", int.class, Object.class, int.class, int.class
            );
            setSurface.setAccessible(true);
            DisplayMetrics dm = act.getResources().getDisplayMetrics();

            synchronized (sHeadlessReaders) {
                for (Map.Entry<?, ?> e : surfaces.entrySet()) {
                    if (!(e.getKey() instanceof Integer) || !(e.getValue() instanceof SurfaceView)) {
                        continue;
                    }
                    int id = ((Integer) e.getKey()).intValue();
                    SurfaceView sv = (SurfaceView) e.getValue();
                    SurfaceHolder holder = sv.getHolder();
                    Surface realSurf = (holder != null) ? holder.getSurface() : null;
                    boolean realValid = (realSurf != null && realSurf.isValid());
                    if (realValid || sHeadlessReaders.containsKey(id)) {
                        continue;
                    }

                    int w = sv.getWidth() > 0 ? sv.getWidth() : dm.widthPixels;
                    int h = sv.getHeight() > 0 ? sv.getHeight() : dm.heightPixels;
                    if (w < 64) w = 64;
                    if (w > 2048) w = 2048;
                    if (h < 64) h = 64;
                    if (h > 2048) h = 2048;

                    ImageReader reader = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3);
                    reader.setOnImageAvailableListener(new ImageReader.OnImageAvailableListener() {
                        @Override
                        public void onImageAvailable(ImageReader r) {
                            Image img = null;
                            try {
                                img = r.acquireLatestImage();
                            } catch (Throwable ignored) {
                            } finally {
                                if (img != null) {
                                    try { img.close(); } catch (Throwable ignored) {}
                                }
                            }
                        }
                    }, sMainHandler);
                    sHeadlessReaders.put(id, reader);
                    setSurface.invoke(null, id, reader.getSurface(), w, h);
                    Log.i(TAG, "Supplied headless ImageReader Surface for QtSurface id=" + id + " (" + w + "x" + h + ")");
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "supplyHeadlessSurfacesLocked failed: " + t.getMessage());
        }
    }

    private static void cleanupHeadlessSurfaces(final boolean force) {
        sMainHandler.post(new Runnable() {
            @Override
            public void run() {
                synchronized (sHeadlessReaders) {
                    if (sHeadlessReaders.isEmpty()) return;
                    if (force) {
                        int n = sHeadlessReaders.size();
                        for (ImageReader r : sHeadlessReaders.values()) {
                            try { r.close(); } catch (Throwable ignored) {}
                        }
                        sHeadlessReaders.clear();
                        Log.i(TAG, "Force-released " + n + " headless ImageReader surface(s)");
                        return;
                    }

                    Map<?, ?> surfaces = null;
                    try {
                        Class<?> qtNativeCls = Class.forName("org.qtproject.qt5.android.QtNative");
                        Object delegate = qtNativeCls.getMethod("activityDelegate").invoke(null);
                        if (delegate != null) {
                            Field sf = delegate.getClass().getDeclaredField("m_surfaces");
                            sf.setAccessible(true);
                            surfaces = (Map<?, ?>) sf.get(delegate);
                        }
                    } catch (Throwable ignored) {
                    }

                    List<Integer> toRemove = new ArrayList<Integer>();
                    for (Integer id : sHeadlessReaders.keySet()) {
                        Object svObj = (surfaces != null) ? surfaces.get(id) : null;
                        if (!(svObj instanceof SurfaceView)) {
                            toRemove.add(id);
                            continue;
                        }
                        SurfaceHolder holder = ((SurfaceView) svObj).getHolder();
                        Surface realSurf = (holder != null) ? holder.getSurface() : null;
                        if (realSurf != null && realSurf.isValid()) {
                            toRemove.add(id);
                        }
                    }

                    for (Integer id : toRemove) {
                        ImageReader r = sHeadlessReaders.remove(id);
                        if (r != null) {
                            try { r.close(); } catch (Throwable ignored) {}
                        }
                    }
                    if (!toRemove.isEmpty()) {
                        Log.i(TAG, "Released " + toRemove.size() + " headless ImageReader surface(s) after unlock handoff");
                    }
                }
            }
        });
    }

    public static boolean ensureQtStarted() {
        try {
            final Class<?> qtNativeCls = Class.forName("org.qtproject.qt5.android.QtNative");
            Method actMethod = qtNativeCls.getMethod("activity");
            final Activity act = (Activity) actMethod.invoke(null);
            if (act == null) return false;

            act.runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    try {
                        if (act.getWindow() == null) return;
                        View decor = act.getWindow().getDecorView();
                        View qtLayout = findQtLayout(decor);
                        if (qtLayout != null) {
                            try {
                                Field f = qtLayout.getClass().getDeclaredField("m_startApplicationRunnable");
                                f.setAccessible(true);
                                Runnable startRunnable = (Runnable) f.get(qtLayout);
                                if (startRunnable != null) {
                                    DisplayMetrics dm = act.getResources().getDisplayMetrics();
                                    try {
                                        Method handleSize = qtLayout.getClass().getDeclaredMethod(
                                            "handleSizeChanged", int.class, int.class, int.class, int.class
                                        );
                                        handleSize.setAccessible(true);
                                        handleSize.invoke(qtLayout, dm.widthPixels, dm.heightPixels, 0, 0);
                                    } catch (Throwable inner) {
                                        Log.w(TAG, "handleSizeChanged note: " + inner.getMessage());
                                    }
                                    f.set(qtLayout, null);
                                    startRunnable.run();
                                    Log.i(TAG, "Kickstarted QtNative.startApplication() while screen locked/off");
                                }
                            } catch (NoSuchFieldException ignored) {
                            }
                        }
                        supplyHeadlessSurfacesLocked(act, qtNativeCls);
                    } catch (Throwable t) {
                        Log.w(TAG, "ensureQtStarted UI runnable failed: " + t.getMessage());
                    }
                }
            });
            return true;
        } catch (Throwable t) {
            return false;
        }
    }

    public static void ensureStarted(Context ctx, int port) {
        if (ctx == null) return;
        if (sRunning) {
            acquirePersistentWakeLock(ctx);
            return;
        }
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            Intent intent = new Intent(appCtx, McpForegroundService.class);
            intent.setAction(ACTION_START);
            intent.putExtra(EXTRA_PORT, port);
            if (Build.VERSION.SDK_INT >= 26) {
                appCtx.startForegroundService(intent);
            } else {
                appCtx.startService(intent);
            }
            Log.i(TAG, "Requested McpForegroundService start (port=" + port + ")");
        } catch (Throwable t) {
            Log.e(TAG, "ensureStarted failed: " + t.getMessage(), t);
        }
    }

    public static void requestStop(Context ctx) {
        if (ctx == null) return;
        try {
            Context appCtx = ctx.getApplicationContext();
            if (appCtx == null) appCtx = ctx;
            appCtx.stopService(new Intent(appCtx, McpForegroundService.class));
            Log.i(TAG, "Requested McpForegroundService stop");
        } catch (Throwable t) {
            Log.e(TAG, "requestStop failed: " + t.getMessage(), t);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        try {
            mScreenReceiver = new BroadcastReceiver() {
                @Override
                public void onReceive(Context context, Intent intent) {
                    if (intent == null) return;
                    String act = intent.getAction();
                    if (Intent.ACTION_SCREEN_OFF.equals(act)) {
                        ensureQtStarted();
                    } else if (Intent.ACTION_USER_PRESENT.equals(act)) {
                        sLastUnlockMs = SystemClock.elapsedRealtime();
                        Log.i(TAG, "Device unlocked (ACTION_USER_PRESENT)");
                        mMainHandler.postDelayed(new Runnable() {
                            @Override
                            public void run() { cleanupHeadlessSurfaces(false); }
                        }, 2500L);
                        mMainHandler.postDelayed(new Runnable() {
                            @Override
                            public void run() { cleanupHeadlessSurfaces(false); }
                        }, 5000L);
                    } else if (Intent.ACTION_SCREEN_ON.equals(act) && !isDeviceLocked(context)) {
                        sLastUnlockMs = SystemClock.elapsedRealtime();
                        mMainHandler.postDelayed(new Runnable() {
                            @Override
                            public void run() { cleanupHeadlessSurfaces(false); }
                        }, 2500L);
                        mMainHandler.postDelayed(new Runnable() {
                            @Override
                            public void run() { cleanupHeadlessSurfaces(false); }
                        }, 5000L);
                    }
                }
            };
            IntentFilter filter = new IntentFilter();
            filter.addAction(Intent.ACTION_USER_PRESENT);
            filter.addAction(Intent.ACTION_SCREEN_ON);
            filter.addAction(Intent.ACTION_SCREEN_OFF);
            if (Build.VERSION.SDK_INT >= 33) {
                registerReceiver(mScreenReceiver, filter, 4 /* Context.RECEIVER_NOT_EXPORTED */);
            } else {
                registerReceiver(mScreenReceiver, filter);
            }
        } catch (Throwable t) {
            Log.w(TAG, "registerReceiver(screen) failed: " + t.getMessage());
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            sRunning = false;
            mMainHandler.removeCallbacks(mHeartbeatRunnable);
            releaseWakeLock();
            if (Build.VERSION.SDK_INT >= 24) {
                stopForeground(STOP_FOREGROUND_REMOVE);
            } else {
                stopForeground(true);
            }
            stopSelf();
            Log.i(TAG, "McpForegroundService stopped via action");
            return START_NOT_STICKY;
        }

        int port = (intent != null) ? intent.getIntExtra(EXTRA_PORT, 9877) : 9877;

        if (Build.VERSION.SDK_INT >= 26) {
            NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm != null) {
                NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID,
                    "Drawpile MCP Bridge",
                    NotificationManager.IMPORTANCE_LOW
                );
                ch.setDescription("Keeps Drawpile MCP TCP bridge active in the background & lockscreen");
                ch.setShowBadge(false);
                nm.createNotificationChannel(ch);
            }
        }

        int piFlags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= 23) {
            piFlags |= PendingIntent.FLAG_IMMUTABLE;
        }

        Intent openIntent = new Intent();
        openIntent.setClassName(this, "net.drawpile.android.MainActivity");
        openIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        PendingIntent openPi = PendingIntent.getActivity(this, 0, openIntent, piFlags);

        Intent stopIntent = new Intent(this, McpForegroundService.class);
        stopIntent.setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(this, 1, stopIntent, piFlags);

        Notification.Builder builder = (Build.VERSION.SDK_INT >= 26)
            ? new Notification.Builder(this, CHANNEL_ID)
            : new Notification.Builder(this);

        builder.setSmallIcon(android.R.drawable.ic_menu_edit)
            .setContentTitle("Drawpile MCP Active")
            .setContentText("Antigravity bridge listening on 127.0.0.1:" + port)
            .setOngoing(true)
            .setContentIntent(openPi)
            .addAction(android.R.drawable.ic_menu_close_clear_cancel, "Stop", stopPi);

        Notification notif = builder.build();

        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        } else {
            startForeground(NOTIF_ID, notif);
        }

        sRunning = true;
        acquirePersistentWakeLock(this);
        mMainHandler.removeCallbacks(mHeartbeatRunnable);
        mMainHandler.postDelayed(mHeartbeatRunnable, 1500L);

        Log.i(TAG, "McpForegroundService started in foreground (specialUse, port=" + port + ")");
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        sRunning = false;
        mMainHandler.removeCallbacks(mHeartbeatRunnable);
        releaseWakeLock();
        if (Build.VERSION.SDK_INT >= 24) {
            stopForeground(STOP_FOREGROUND_REMOVE);
        } else {
            stopForeground(true);
        }
        stopSelf();
        super.onTaskRemoved(rootIntent);
    }

    @Override
    public void onDestroy() {
        sRunning = false;
        mMainHandler.removeCallbacks(mHeartbeatRunnable);
        releaseWakeLock();
        cleanupHeadlessSurfaces(true);
        if (mScreenReceiver != null) {
            try {
                unregisterReceiver(mScreenReceiver);
            } catch (Throwable ignored) {
            }
            mScreenReceiver = null;
        }
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
