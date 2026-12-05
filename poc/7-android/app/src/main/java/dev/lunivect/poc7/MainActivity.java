/*
 * PoC-7 MainActivity (T2-AND-02): thin GameActivity subclass.
 * Loads libpoc7_android.so and logs Java lifecycle + configuration events for correlation
 * with native APP_CMD_* and Vulkan swapchain events.
 * SPDX-License-Identifier: MIT
 */
package dev.lunivect.poc7;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import com.google.androidgamesdk.GameActivity;

public class MainActivity extends GameActivity {
    private static final String TAG = "LnvPoc7";
    private static final String ACTION_CONTROL = "dev.lunivect.poc7.CONTROL";

    static {
        System.loadLibrary("poc7_android");
    }

    private native void nativeRequestIme(boolean show);
    private native void nativeClearTextState();
    private native void nativeDumpStats();

    private final BroadcastReceiver controlReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String cmd = intent.getStringExtra("cmd");
            if (cmd == null) return;
            Log.i(TAG, "JAVA_CONTROL cmd=" + cmd);
            if ("ime_show".equals(cmd)) {
                nativeRequestIme(true);
            } else if ("ime_hide".equals(cmd)) {
                nativeRequestIme(false);
            } else if ("ime_clear".equals(cmd)) {
                nativeClearTextState();
            } else if ("stats".equals(cmd)) {
                nativeDumpStats();
            } else if ("orient_portrait".equals(cmd)) {
                setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
            } else if ("orient_landscape".equals(cmd)) {
                setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);
            } else if ("orient_rev_landscape".equals(cmd)) {
                setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE);
            } else if ("orient_rev_portrait".equals(cmd)) {
                setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT);
            } else if ("orient_user".equals(cmd)) {
                setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_FULL_USER);
            } else if ("finish".equals(cmd)) {
                finish();
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        Log.i(TAG, "JAVA_LIFECYCLE onCreate sdk=" + Build.VERSION.SDK_INT);
        super.onCreate(savedInstanceState);
        IntentFilter filter = new IntentFilter(ACTION_CONTROL);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(controlReceiver, filter, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(controlReceiver, filter);
        }
    }

    @Override
    protected void onStart() {
        Log.i(TAG, "JAVA_LIFECYCLE onStart");
        super.onStart();
    }

    @Override
    protected void onResume() {
        Log.i(TAG, "JAVA_LIFECYCLE onResume");
        super.onResume();
    }

    @Override
    protected void onPause() {
        Log.i(TAG, "JAVA_LIFECYCLE onPause");
        super.onPause();
    }

    @Override
    protected void onStop() {
        Log.i(TAG, "JAVA_LIFECYCLE onStop");
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        Log.i(TAG, "JAVA_LIFECYCLE onDestroy");
        try {
            unregisterReceiver(controlReceiver);
        } catch (IllegalArgumentException ignored) {
        }
        super.onDestroy();
    }

    @Override
    public void onConfigurationChanged(Configuration newConfig) {
        Log.i(TAG, "JAVA_CONFIG orientation=" + newConfig.orientation
                + " dpi=" + newConfig.densityDpi
                + " sw=" + newConfig.screenWidthDp + "x" + newConfig.screenHeightDp);
        super.onConfigurationChanged(newConfig);
    }
}
