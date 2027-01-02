/*
 * Lunivect App - hold the Android starting window until the first frame is presented (KI-2410).
 * SPDX-License-Identifier: MIT
 *
 * Uses the standard Android ViewTreeObserver.OnPreDrawListener gate so the system splash screen
 * stays visible until Lunivect presents its first frame (or a 3-second fallback expires), preventing
 * a black flash from an empty SurfaceView.
 */
package org.lunivect.app;

import android.app.Activity;
import android.app.Application;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.Window;

import java.util.IdentityHashMap;

public final class LnvFirstFrame {
    private static final String TAG = "Lunivect";
    private static final long TIMEOUT_MS = 3000L;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final IdentityHashMap<Activity, Hold> HOLDS = new IdentityHashMap<>();
    private static final IdentityHashMap<Activity, Boolean> DONE = new IdentityHashMap<>();
    private static boolean sLifecycleRegistered;

    private LnvFirstFrame() {}

    private static final Application.ActivityLifecycleCallbacks LIFECYCLE =
            new Application.ActivityLifecycleCallbacks() {
                @Override public void onActivityCreated(Activity a, Bundle b) {}
                @Override public void onActivityStarted(Activity a) {}
                @Override public void onActivityResumed(Activity a) {}
                @Override public void onActivityPaused(Activity a) {}
                @Override public void onActivityStopped(Activity a) {}
                @Override public void onActivitySaveInstanceState(Activity a, Bundle b) {}

                @Override public void onActivityDestroyed(Activity a) {
                    DONE.remove(a);
                    releaseOnMain(a, false);
                }
            };

    private static final class Hold {
        final View decor;
        boolean released;
        final ViewTreeObserver.OnPreDrawListener preDraw;
        final View.OnAttachStateChangeListener attach;
        final Runnable timeout;

        Hold(final Activity activity, final View decorView) {
            this.decor = decorView;
            this.preDraw = new ViewTreeObserver.OnPreDrawListener() {
                @Override public boolean onPreDraw() {
                    if (!released) return false;
                    final ViewTreeObserver vto = decor.getViewTreeObserver();
                    if (vto.isAlive()) vto.removeOnPreDrawListener(this);
                    return true;
                }
            };
            this.attach = new View.OnAttachStateChangeListener() {
                @Override public void onViewAttachedToWindow(View v) {}
                @Override public void onViewDetachedFromWindow(View v) {
                    releaseOnMain(activity, false);
                }
            };
            this.timeout = new Runnable() {
                @Override public void run() {
                    if (released) return;
                    Log.w(TAG, "LnvFirstFrame: first frame did not arrive within " + TIMEOUT_MS + " ms; releasing draw hold");
                    releaseOnMain(activity, true);
                }
            };
        }
    }

    /**
     * Hold the Activity's first draw until {@link #done(Activity)} is called (or the 3 s fallback fires).
     * Call from {@code Activity.onCreate} for custom {@code GameActivity} subclasses.
     */
    public static void hold(final Activity activity) {
        if (activity == null) return;
        if (Looper.myLooper() == Looper.getMainLooper()) {
            holdOnMain(activity);
        } else {
            MAIN.post(new Runnable() {
                @Override public void run() { holdOnMain(activity); }
            });
        }
    }

    /** Release the draw hold for {@code activity}. Safe from any thread (called via JNI after first present). */
    public static void done(final Activity activity) {
        if (activity == null) return;
        if (Looper.myLooper() == Looper.getMainLooper()) {
            markDoneOnMain(activity);
        } else {
            MAIN.post(new Runnable() {
                @Override public void run() { markDoneOnMain(activity); }
            });
        }
    }

    private static void markDoneOnMain(final Activity activity) {
        if (!activity.isDestroyed()) {
            ensureLifecycle(activity);
            DONE.put(activity, Boolean.TRUE);
        }
        releaseOnMain(activity, true);
    }

    private static void ensureLifecycle(final Activity activity) {
        if (!sLifecycleRegistered) {
            final Application app = activity.getApplication();
            if (app != null) {
                app.registerActivityLifecycleCallbacks(LIFECYCLE);
                sLifecycleRegistered = true;
            }
        }
    }

    private static void holdOnMain(final Activity activity) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        if (DONE.containsKey(activity)) return;
        final Window window = activity.getWindow();
        if (window == null) return;
        final View decor = window.getDecorView();
        if (decor == null) return;

        ensureLifecycle(activity);

        releaseOnMain(activity, false);

        final Hold h = new Hold(activity, decor);
        HOLDS.put(activity, h);
        decor.addOnAttachStateChangeListener(h.attach);
        decor.getViewTreeObserver().addOnPreDrawListener(h.preDraw);
        MAIN.postDelayed(h.timeout, TIMEOUT_MS);
    }

    private static void releaseOnMain(final Activity activity, final boolean invalidate) {
        final Hold h = HOLDS.remove(activity);
        if (h == null) return;
        h.released = true;
        MAIN.removeCallbacks(h.timeout);
        h.decor.removeOnAttachStateChangeListener(h.attach);
        final ViewTreeObserver vto = h.decor.getViewTreeObserver();
        if (vto.isAlive()) vto.removeOnPreDrawListener(h.preDraw);
        if (invalidate) h.decor.invalidate();
    }
}
