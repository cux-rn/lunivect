/*
 * Lunivect Platform - what plays, on the lock screen, in the notifications and on headphones: a MediaSession and its notification, for
 * src/platform/media_controls_android.c (RFC-0031 section 3).
 * SPDX-License-Identifier: MIT
 *
 * The system shows a session only together with a notification. While something plays the notification belongs to LnvMediaPlaybackService,
 * if the program has it in its manifest: then the sound goes on behind a locked screen. Without the service it is an ordinary one.
 */
package org.lunivect.platform;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.UUID;

import org.lunivect.audio.LnvAudioFocus;

public final class LnvMediaSession {
    static final int NOTIFICATION = 0x4c4e564d;

    /* LnvMediaPlaybackState, LnvMediaControlCaps and LnvMediaControlCmd. */
    private static final int STOPPED = 0, PAUSED = 1, PLAYING = 2;
    private static final int CAP_PLAY = 1, CAP_PAUSE = 2, CAP_STOP = 4, CAP_NEXT = 8, CAP_PREVIOUS = 16, CAP_SEEK = 32, CAP_RATE = 64;
    private static final int PLAY = 1, PAUSE = 2, STOP = 4, NEXT = 5, PREVIOUS = 6, SEEK_TO = 7, SET_RATE = 9;

    private static final String CHANNEL = "org.lunivect.media", PRESSED = "org.lunivect.media.PRESSED";
    private static final int LARGEST_COVER = 512;                     /* it goes through a transaction, which is small */
    private static final long PATIENCE_MS = 10 * 60 * 1000;           /* paused for so long: the service lets go, and the process may end */

    private LnvMediaSession() {}

    private static final Handler MAIN = new Handler(Looper.getMainLooper());

    /* All of it on the main thread. */
    private static Context sContext;
    private static MediaSession sSession;
    private static boolean sWantsService, sWantsFocus;
    private static LnvMediaPlaybackService sService;
    private static int sState, sCaps, sCover;                         /* sCover: which one was asked for last */
    private static long sPosition, sDuration, sSince;                 /* milliseconds, sSince of elapsedRealtime */
    private static float sRate = 1.0f;
    private static String sTitle, sArtist, sAlbum, sTrack;
    private static Bitmap sPicture;
    private static final String KEY = UUID.randomUUID().toString();   /* before API 33 anybody could press our buttons */

    private static final MediaSession.Callback PRESSES = new MediaSession.Callback() {
        @Override public void onPlay() { say(PLAY, 0); }
        @Override public void onPause() { say(PAUSE, 0); }
        @Override public void onStop() { say(STOP, 0); }
        @Override public void onSkipToNext() { say(NEXT, 0); }
        @Override public void onSkipToPrevious() { say(PREVIOUS, 0); }
        @Override public void onSeekTo(long ms) { say(SEEK_TO, ms); }
        @Override public void onSetPlaybackSpeed(float speed) { say(SET_RATE, Math.round(speed * 1000.0)); }
    };
    private static final BroadcastReceiver BUTTONS = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (KEY.equals(intent.getStringExtra("key"))) say(intent.getIntExtra("cmd", 0), 0);
        }
    };
    private static final Runnable LET_GO = new Runnable() {
        @Override public void run() {
            if (sService == null || sState == PLAYING) return;
            if (LnvAudioFocus.waits()) MAIN.postDelayed(this, PATIENCE_MS);        /* a long call: it goes on afterwards */
            else sService.rest();
        }
    };

    private static void say(int cmd, long value) {
        LnvSystem.media(cmd, ByteBuffer.allocate(8).order(ByteOrder.nativeOrder()).putLong(value).array());
    }

    /* ---- What the program says: any thread ------------------------------------------------------- */

    public static void begin(final Activity activity, final String name, final boolean service, final boolean focus) {
        final Context context = activity.getApplicationContext();
        MAIN.post(new Runnable() {
            @Override public void run() {
                final IntentFilter pressed = new IntentFilter(PRESSED);
                if (sSession != null) end();
                sContext = context;
                sWantsService = service && has(context);
                sWantsFocus = focus;
                sState = STOPPED;
                sSession = new MediaSession(context, "Lunivect");
                sSession.setCallback(PRESSES, MAIN);
                if (Build.VERSION.SDK_INT >= 33) context.registerReceiver(BUTTONS, pressed, Context.RECEIVER_NOT_EXPORTED);
                else context.registerReceiver(BUTTONS, pressed);
                final NotificationChannel c = new NotificationChannel(CHANNEL, named(context, name), NotificationManager.IMPORTANCE_LOW);
                c.setShowBadge(false);
                manager().createNotificationChannel(c);
            }
        });
    }

    /** What stands for the program in the settings of its notifications. The system throws at an empty one. */
    static CharSequence named(Context context, String name) {
        if (name != null && !name.isEmpty()) return name;
        final CharSequence label = context.getApplicationInfo().loadLabel(context.getPackageManager());
        return label != null && label.length() != 0 ? label : context.getPackageName();
    }

    public static void finish() {
        MAIN.post(new Runnable() { @Override public void run() { end(); } });
    }

    public static void state(final int state, final int caps) {
        MAIN.post(new Runnable() {
            @Override public void run() {
                if (sSession == null) return;
                sPosition = now();
                sSince = SystemClock.elapsedRealtime();
                sState = state;
                sCaps = caps;
                if (sWantsFocus && (state != PAUSED || !LnvAudioFocus.waits())) LnvAudioFocus.instead(sContext, state == PLAYING);
                show(true);
            }
        });
    }

    /** `ms`: where it is at this moment. */
    public static void timeline(final long ms, final long duration, final float rate) {
        final long since = SystemClock.elapsedRealtime();
        MAIN.post(new Runnable() {
            @Override public void run() {
                final boolean other = duration != sDuration;
                if (sSession == null) return;
                sPosition = ms;
                sSince = since;
                sDuration = duration;
                sRate = rate;
                show(other);
            }
        });
    }

    /** One of `encoded` (a file) and `rgba` (straight), or none. */
    public static void metadata(final String title, final String artist, final String album, final String track, final long duration, final byte[] encoded,
                         final byte[] rgba, final int width, final int height) {
        final long since = SystemClock.elapsedRealtime();
        final boolean picture = encoded != null || rgba != null;
        MAIN.post(new Runnable() {
            @Override public void run() {
                if (sSession == null) return;
                if (track == null || !track.equals(sTrack)) {         /* another: from its beginning */
                    sPosition = 0;
                    sSince = since;
                }
                sTitle = title;
                sArtist = artist;
                sAlbum = album;
                sTrack = track;
                sDuration = duration;
                sPicture = null;
                final int which = ++sCover;
                show(true);
                if (!picture) return;
                new Thread("lnv-cover") {                             /* a large one takes longer than a frame */
                    @Override public void run() {
                        final Bitmap b = encoded != null ? decode(encoded) : bitmap(rgba, width, height);
                        MAIN.post(new Runnable() {
                            @Override public void run() {
                                if (sSession == null || which != sCover) return;
                                sPicture = b;
                                show(true);
                            }
                        });
                    }
                }.start();
            }
        });
    }

    /* ---- The cover ------------------------------------------------------------------------------- */

    private static Bitmap decode(byte[] file) {
        final BitmapFactory.Options o = new BitmapFactory.Options();
        try {
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeByteArray(file, 0, file.length, o);
            if (o.outWidth <= 0 || o.outHeight <= 0) return null;
            o.inJustDecodeBounds = false;
            o.inSampleSize = Math.max(1, Integer.highestOneBit(Math.max(o.outWidth, o.outHeight) / LARGEST_COVER));
            return small(BitmapFactory.decodeByteArray(file, 0, file.length, o));
        } catch (RuntimeException | OutOfMemoryError e) {             /* then there is none */
            return null;
        }
    }

    private static Bitmap bitmap(byte[] rgba, int width, int height) {
        try {
            final Bitmap b = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
            for (int i = 0; i + 3 < rgba.length; i += 4) {            /* it wants its colours multiplied */
                final int a = rgba[i + 3] & 255;
                if (a == 255) continue;
                for (int k = 0; k < 3; k++) rgba[i + k] = (byte) (((rgba[i + k] & 255) * a + 127) / 255);
            }
            b.copyPixelsFromBuffer(ByteBuffer.wrap(rgba));
            return small(b);
        } catch (RuntimeException | OutOfMemoryError e) {
            return null;
        }
    }

    private static Bitmap small(Bitmap b) {
        final int most = b != null ? Math.max(b.getWidth(), b.getHeight()) : 0;
        if (most <= LARGEST_COVER) return b;
        return Bitmap.createScaledBitmap(b, Math.max(1, b.getWidth() * LARGEST_COVER / most), Math.max(1, b.getHeight() * LARGEST_COVER / most), true);
    }

    /* ---- What the system shows: the main thread --------------------------------------------------- */

    private static NotificationManager manager() {
        return (NotificationManager) sContext.getSystemService(Context.NOTIFICATION_SERVICE);
    }

    private static boolean has(Context context) {
        try {
            context.getPackageManager().getServiceInfo(new ComponentName(context, LnvMediaPlaybackService.class), 0);
        } catch (PackageManager.NameNotFoundException e) {
            android.util.Log.w("Lunivect", "the sound ends in the background: LnvMediaPlaybackService is not in the manifest");
            return false;
        }
        /* The system ends a program that starts its service and may not show it. */
        if ((Build.VERSION.SDK_INT < 28 || may(context, "android.permission.FOREGROUND_SERVICE"))
                && (Build.VERSION.SDK_INT < 34 || may(context, "android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK"))) return true;
        android.util.Log.w("Lunivect", "the sound ends in the background: FOREGROUND_SERVICE, FOREGROUND_SERVICE_MEDIA_PLAYBACK are not in the manifest");
        return false;
    }

    private static boolean may(Context context, String permission) {
        return context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED;
    }

    private static long now() {
        return sState == PLAYING ? sPosition + (long) ((SystemClock.elapsedRealtime() - sSince) * (double) sRate) : sPosition;
    }

    private static boolean can(int cap) { return (sCaps & cap) != 0; }

    /** all: not only the place. */
    private static void show(boolean all) {
        long actions = 0;
        if (can(CAP_PLAY)) actions |= PlaybackState.ACTION_PLAY;
        if (can(CAP_PAUSE)) actions |= PlaybackState.ACTION_PAUSE;
        if (can(CAP_PLAY) || can(CAP_PAUSE)) actions |= PlaybackState.ACTION_PLAY_PAUSE;
        if (can(CAP_STOP)) actions |= PlaybackState.ACTION_STOP;
        if (can(CAP_NEXT)) actions |= PlaybackState.ACTION_SKIP_TO_NEXT;
        if (can(CAP_PREVIOUS)) actions |= PlaybackState.ACTION_SKIP_TO_PREVIOUS;
        if (can(CAP_SEEK) && sDuration > 0) actions |= PlaybackState.ACTION_SEEK_TO;
        if (can(CAP_RATE) && Build.VERSION.SDK_INT >= 31) actions |= PlaybackState.ACTION_SET_PLAYBACK_SPEED;
        /* The system goes on from here by itself, at this rate. */
        sSession.setPlaybackState(new PlaybackState.Builder().setActions(actions)
                .setState(sState == PLAYING ? PlaybackState.STATE_PLAYING : sState == STOPPED ? PlaybackState.STATE_STOPPED : PlaybackState.STATE_PAUSED,
                          sPosition, sState == PLAYING ? sRate : 0.0f, sSince).build());
        if (!all) return;
        sSession.setMetadata(new MediaMetadata.Builder().putString(MediaMetadata.METADATA_KEY_TITLE, sTitle)
                .putString(MediaMetadata.METADATA_KEY_ARTIST, sArtist).putString(MediaMetadata.METADATA_KEY_ALBUM, sAlbum)
                .putString(MediaMetadata.METADATA_KEY_MEDIA_ID, sTrack).putLong(MediaMetadata.METADATA_KEY_DURATION, sDuration > 0 ? sDuration : -1)
                .putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, sPicture).build());
        sSession.setActive(sState != STOPPED);
        MAIN.removeCallbacks(LET_GO);
        if (sState == STOPPED) {
            hide();
            return;
        }
        if (sState != PLAYING) MAIN.postDelayed(LET_GO, PATIENCE_MS);
        if (sState == PLAYING && sWantsService && front()) return;
        if (sService == null || !sService.shows(notification())) manager().notify(NOTIFICATION, notification());
    }

    /** False: it is not in front of the others, and the notification is an ordinary one. */
    private static boolean front() {
        if (sService != null) return sService.front(notification());
        try {
            sContext.startForegroundService(new Intent(sContext, LnvMediaPlaybackService.class));
            manager().notify(NOTIFICATION, notification());           /* until it comes */
            return true;
        } catch (RuntimeException e) {                                /* in the background it may not be started, without the permission neither */
            android.util.Log.w("Lunivect", "the sound may end in the background: " + e.getMessage());
            return false;
        }
    }

    /** The service is there, or gone again (null). False: nobody needs it any more. */
    static boolean service(LnvMediaPlaybackService service) {
        sService = service;
        return service != null && sSession != null && sState != STOPPED;
    }

    private static void hide() {
        if (sService != null) sService.stop();
        manager().cancel(NOTIFICATION);
    }

    private static void end() {
        if (sSession == null) return;
        MAIN.removeCallbacks(LET_GO);
        sState = STOPPED;
        if (sWantsFocus && sContext != null) LnvAudioFocus.instead(sContext, false);
        hide();
        sSession.release();
        sSession = null;
        sTitle = sArtist = sAlbum = sTrack = null;
        sPicture = null;
        sPosition = sDuration = 0;
        sRate = 1.0f;
        sContext.unregisterReceiver(BUTTONS);
    }

    private static Notification.Action button(int icon, String name, int cmd) {
        final Intent press = new Intent(PRESSED).setPackage(sContext.getPackageName()).putExtra("cmd", cmd).putExtra("key", KEY);
        return new Notification.Action.Builder(android.graphics.drawable.Icon.createWithResource(sContext, icon), name,
                PendingIntent.getBroadcast(sContext, cmd, press, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE)).build();
    }

    /** From API 33 on the system makes the buttons itself, from the session. */
    static Notification notification() {
        final Notification.Builder b = new Notification.Builder(sContext, CHANNEL);
        final Intent open = sContext.getPackageManager().getLaunchIntentForPackage(sContext.getPackageName());
        final int own = sContext.getResources().getIdentifier("lnv_media_notification", "drawable", sContext.getPackageName());
        final Notification.MediaStyle style = new Notification.MediaStyle();
        int buttons = 0;
        b.setSmallIcon(own != 0 ? own : android.R.drawable.ic_media_play).setContentTitle(sTitle).setContentText(sArtist).setLargeIcon(sPicture)
                .setCategory(Notification.CATEGORY_TRANSPORT).setVisibility(Notification.VISIBILITY_PUBLIC).setShowWhen(false)
                .setOngoing(sState == PLAYING);
        if (Build.VERSION.SDK_INT >= 31) b.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        if (open != null) b.setContentIntent(PendingIntent.getActivity(sContext, 0, open, PendingIntent.FLAG_IMMUTABLE));
        if (Build.VERSION.SDK_INT < 33) {
            if (can(CAP_PREVIOUS)) {
                b.addAction(button(android.R.drawable.ic_media_previous, "<<", PREVIOUS));
                buttons++;
            }
            if (sState == PLAYING ? can(CAP_PAUSE) : can(CAP_PLAY)) {
                b.addAction(sState == PLAYING ? button(android.R.drawable.ic_media_pause, "||", PAUSE) : button(android.R.drawable.ic_media_play, ">", PLAY));
                buttons++;
            }
            if (can(CAP_NEXT)) {
                b.addAction(button(android.R.drawable.ic_media_next, ">>", NEXT));
                buttons++;
            }
        }
        if (sSession != null) style.setMediaSession(sSession.getSessionToken());
        if (buttons != 0) style.setShowActionsInCompactView(buttons == 1 ? new int[] {0} : buttons == 2 ? new int[] {0, 1} : new int[] {0, 1, 2});
        return b.setStyle(style).build();
    }
}
