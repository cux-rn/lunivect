/*
 * Lunivect Platform - Android predictive-back & moveTaskToBack helper (RFC-0025 §6).
 * SPDX-License-Identifier: MIT
 *
 * Uses Activity.runOnUiThread (fire-and-forget from the native Lunivect thread; RFC-0025 §3.1.1)
 * and keeps WeakHashMap entries keyed by Activity so destroyed Activities are never retained.
 */
package org.lunivect.platform;

import android.app.Activity;
import android.os.Build;
import android.window.BackEvent;
import android.window.OnBackAnimationCallback;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.util.WeakHashMap;

public final class LnvBackHelper {
    private static final int PHASE_COMMIT = 0;
    private static final int PHASE_PREDICTIVE_START = 1;
    private static final int PHASE_PREDICTIVE_PROGRESS = 2;
    private static final int PHASE_PREDICTIVE_CANCEL = 3;

    private static final int EDGE_NONE = 0;
    private static final int EDGE_LEFT = 1;
    private static final int EDGE_RIGHT = 2;

    private static final WeakHashMap<Activity, Object> sCallbacks = new WeakHashMap<>();

    private LnvBackHelper() {}

    private static native void nativeOnBack(long bridgeId, int phase, int edge,
                                            float progress, float touchX, float touchY);

    private static native void nativeOnBackCallbackState(long bridgeId, boolean registered);

    private static int mapEdge(int edge) {
        if (edge == BackEvent.EDGE_LEFT) return EDGE_LEFT;
        if (edge == BackEvent.EDGE_RIGHT) return EDGE_RIGHT;
        return EDGE_NONE;
    }

    public static void setIntercept(final Activity activity, final long bridgeId, final boolean intercept) {
        if (activity == null || Build.VERSION.SDK_INT < 33) return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (Build.VERSION.SDK_INT < 33) return;
                if (activity.isDestroyed()) {
                    sCallbacks.remove(activity);
                    nativeOnBackCallbackState(bridgeId, false);
                    return;
                }
                OnBackInvokedDispatcher disp = activity.getOnBackInvokedDispatcher();
                if (disp == null) {
                    nativeOnBackCallbackState(bridgeId, false);
                    return;
                }
                Object existing = sCallbacks.get(activity);
                if (!intercept) {
                    if (existing != null) {
                        try {
                            disp.unregisterOnBackInvokedCallback((OnBackInvokedCallback) existing);
                        } catch (RuntimeException ignored) {
                        }
                        sCallbacks.remove(activity);
                    }
                    nativeOnBackCallbackState(bridgeId, false);
                    return;
                }
                if (existing != null) {
                    nativeOnBackCallbackState(bridgeId, true);
                    return;
                }
                OnBackInvokedCallback cb;
                if (Build.VERSION.SDK_INT >= 34) {
                    cb = new OnBackAnimationCallback() {
                        @Override
                        public void onBackStarted(BackEvent backEvent) {
                            nativeOnBack(bridgeId, PHASE_PREDICTIVE_START,
                                    mapEdge(backEvent.getSwipeEdge()), 0.0f,
                                    backEvent.getTouchX(), backEvent.getTouchY());
                        }

                        @Override
                        public void onBackProgressed(BackEvent backEvent) {
                            nativeOnBack(bridgeId, PHASE_PREDICTIVE_PROGRESS,
                                    mapEdge(backEvent.getSwipeEdge()),
                                    backEvent.getProgress(),
                                    backEvent.getTouchX(), backEvent.getTouchY());
                        }

                        @Override
                        public void onBackCancelled() {
                            nativeOnBack(bridgeId, PHASE_PREDICTIVE_CANCEL,
                                    EDGE_NONE, 0.0f, 0.0f, 0.0f);
                        }

                        @Override
                        public void onBackInvoked() {
                            nativeOnBack(bridgeId, PHASE_COMMIT,
                                    EDGE_NONE, 0.0f, 0.0f, 0.0f);
                        }
                    };
                } else {
                    cb = new OnBackInvokedCallback() {
                        @Override
                        public void onBackInvoked() {
                            nativeOnBack(bridgeId, PHASE_COMMIT,
                                    EDGE_NONE, 0.0f, 0.0f, 0.0f);
                        }
                    };
                }
                try {
                    disp.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb);
                } catch (RuntimeException ignored) {
                    nativeOnBackCallbackState(bridgeId, false);
                    return;
                }
                sCallbacks.put(activity, cb);
                nativeOnBackCallbackState(bridgeId, true);
            }
        });
    }

    public static void moveTaskToBack(final Activity activity) {
        if (activity == null) return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (!activity.isDestroyed()) {
                    activity.moveTaskToBack(true);
                }
            }
        });
    }
}
