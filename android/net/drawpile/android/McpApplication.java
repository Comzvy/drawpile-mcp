package net.drawpile.android;

import android.app.Activity;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Window;
import android.view.WindowManager;
import java.io.BufferedReader;
import java.io.FileReader;
import java.util.concurrent.atomic.AtomicBoolean;
import org.qtproject.qt5.android.bindings.QtApplication;

public class McpApplication extends QtApplication {
    private static final String TAG = "DrawpileMCP";
    private static volatile Context sAppContext = null;
    private static final AtomicBoolean sBridgeLoaded = new AtomicBoolean(false);
    private static final AtomicBoolean sNotifRequested = new AtomicBoolean(false);

    public static Context getAppContext() {
        return sAppContext;
    }

    private static void keepScreenOn(Activity activity) {
        if (activity == null) return;
        try {
            Window window = activity.getWindow();
            if (window != null) {
                window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            }
        } catch (Throwable t) {
            Log.w(TAG, "FLAG_KEEP_SCREEN_ON failed: " + t.getMessage());
        }
    }

    private static boolean isLibDrawpileLoaded() {
        BufferedReader br = null;
        try {
            br = new BufferedReader(new FileReader("/proc/self/maps"));
            String line;
            while ((line = br.readLine()) != null) {
                if (line.contains("libDrawpile_arm64-v8a.so")) {
                    return true;
                }
            }
        } catch (Throwable ignored) {
        } finally {
            if (br != null) {
                try {
                    br.close();
                } catch (Throwable ignored) {
                }
            }
        }
        return false;
    }

    private static void startBridgeLoaderThread() {
        Thread loader = new Thread(new Runnable() {
            @Override
            public void run() {
                for (int i = 0; i < 1200; i++) {
                    if (sBridgeLoaded.get()) return;
                    if (isLibDrawpileLoaded()) {
                        if (sBridgeLoaded.compareAndSet(false, true)) {
                            try {
                                System.loadLibrary("drawpile_mcp_arm64-v8a");
                                Log.i(TAG, "Loaded libdrawpile_mcp_arm64-v8a.so");
                            } catch (Throwable t) {
                                sBridgeLoaded.set(false);
                                Log.e(TAG, "Failed to load libdrawpile_mcp_arm64-v8a.so: " + t.getMessage(), t);
                            }
                        }
                        return;
                    }
                    try {
                        Thread.sleep(50L);
                    } catch (InterruptedException ignored) {
                        return;
                    }
                }
                Log.w(TAG, "Timed out waiting for libDrawpile_arm64-v8a.so to map");
            }
        }, "DrawpileMcpLoader");
        loader.setDaemon(true);
        loader.start();
    }

    @Override
    public void onCreate() {
        super.onCreate();
        sAppContext = getApplicationContext() != null ? getApplicationContext() : this;

        try {
            android.system.Os.setenv("QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED", "0", true);
        } catch (Throwable t) {
            Log.w(TAG, "setenv QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED failed: " + t.getMessage());
        }

        registerActivityLifecycleCallbacks(new ActivityLifecycleCallbacks() {
            @Override
            public void onActivityCreated(Activity activity, Bundle savedInstanceState) {
                keepScreenOn(activity);
                McpForegroundService.ensureStarted(activity, 9877);
                if (Build.VERSION.SDK_INT >= 33 && sNotifRequested.compareAndSet(false, true)) {
                    try {
                        if (activity.checkSelfPermission("android.permission.POST_NOTIFICATIONS")
                                != PackageManager.PERMISSION_GRANTED) {
                            activity.requestPermissions(
                                new String[]{"android.permission.POST_NOTIFICATIONS"},
                                9877
                            );
                        }
                    } catch (Throwable t) {
                        Log.w(TAG, "POST_NOTIFICATIONS request note: " + t.getMessage());
                    }
                }
            }

            @Override
            public void onActivityStarted(Activity activity) {
                keepScreenOn(activity);
            }

            @Override
            public void onActivityResumed(Activity activity) {
                keepScreenOn(activity);
                McpForegroundService.ensureStarted(activity, 9877);
            }

            @Override
            public void onActivityPaused(Activity activity) {}

            @Override
            public void onActivityStopped(Activity activity) {}

            @Override
            public void onActivitySaveInstanceState(Activity activity, Bundle outState) {}

            @Override
            public void onActivityDestroyed(Activity activity) {}
        });

        startBridgeLoaderThread();
    }
}
