/*
 * Lunivect Platform - so that the system lets a program play behind a locked screen (RFC-0031 section 3). A program that wants that says so in
 * its manifest; the AAR does not do it for it (docs/guides, the one about Android):
 *
 *     <uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
 *     <uses-permission android:name="android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK" />
 *     <service android:name="org.lunivect.platform.LnvMediaPlaybackService"
 *         android:foregroundServiceType="mediaPlayback" android:exported="false" />
 *
 * and creates its controls with `enable_bg_audio`.
 * SPDX-License-Identifier: MIT
 */
package org.lunivect.platform;

import android.app.Notification;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;

public final class LnvMediaPlaybackService extends Service {
    private boolean inFront;

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        final boolean wanted = LnvMediaSession.service(this);
        /* Whoever is started like this has to show itself, also if it is over already. */
        if (!front(wanted ? LnvMediaSession.notification() : nothing()) || !wanted) stop();
        return START_NOT_STICKY;
    }

    @Override public void onDestroy() {
        LnvMediaSession.service(null);
        super.onDestroy();
    }

    private Notification nothing() {
        final String channel = "org.lunivect.media";
        final NotificationManager m = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (m.getNotificationChannel(channel) == null) {
            m.createNotificationChannel(new android.app.NotificationChannel(channel, getApplicationInfo().loadLabel(getPackageManager()),
                    NotificationManager.IMPORTANCE_LOW));
        }
        return new Notification.Builder(this, channel).setSmallIcon(android.R.drawable.ic_media_play).build();
    }

    boolean front(Notification n) {
        try {
            if (Build.VERSION.SDK_INT >= 29) startForeground(LnvMediaSession.NOTIFICATION, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
            else startForeground(LnvMediaSession.NOTIFICATION, n);
            inFront = true;
        } catch (RuntimeException e) {                                /* back from a long pause in the background */
            android.util.Log.w("Lunivect", "the sound may end in the background: " + e.getMessage());
            return false;
        }
        return true;
    }

    /** False: the notification is not this one's any more. */
    boolean shows(Notification n) {
        return inFront && front(n);
    }

    /** Somebody has paused, and forgotten it: the notification stays, and can be wiped away. */
    void rest() {
        inFront = false;
        stopForeground(STOP_FOREGROUND_DETACH);
    }

    void stop() {
        inFront = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
        LnvMediaSession.service(null);
    }
}
