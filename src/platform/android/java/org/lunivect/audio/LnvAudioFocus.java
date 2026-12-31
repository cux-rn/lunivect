/*
 * Lunivect Audio - whose turn it is to be heard on Android: the audio focus, the headphones and the background, for
 * src/audio/session_android.c (RFC-0025 section 8.5.2). What is done about it is in src/audio/audio_session.c, which needs no Android.
 * SPDX-License-Identifier: MIT
 *
 * Turning the sound down for a moment is not here: the system does that by itself from API 26 on.
 */
package org.lunivect.audio;

import android.app.Activity;
import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import java.util.ArrayList;

public final class LnvAudioFocus {
    /* As in src/audio/session_phone.h. */
    public static final int TAKEN = 0, GO_ON = 2, AWAY = 3, FRONT = 4, UNPLUGGED = 6, REROUTED = 7, LOST = 9, PLUGGED = 10;

    /** Hears the same as the sound does, on the main thread. */
    public interface Listener { void heard(int what); }

    private static final int FREE = 0, OURS = 1, WAITING = 2;         /* WAITING: somebody has it for a moment, and we are next */

    private LnvAudioFocus() {}

    /** With the lock of the class: nobody is called after unwatch. */
    private static native void nativeHeard(long watch, int what);

    /* All of it with the lock of the class. */
    private static final ArrayList<Long> sWatches = new ArrayList<>();
    private static final ArrayList<Activity> sSeen = new ArrayList<>();
    private static Listener sListener;
    private static AudioManager sManager;                             /* null: the program has no sound yet */
    private static AudioFocusRequest sRequest;
    private static int sFocus = FREE;
    private static boolean sWanted;                                   /* something plays, or would if it could */
    private static boolean sAmbient, sAway, sPlaysAway, sKnowsDevices;

    private static final AudioManager.OnAudioFocusChangeListener FOCUS = new AudioManager.OnAudioFocusChangeListener() {
        @Override public void onAudioFocusChange(int change) { changed(change); }
    };
    private static final BroadcastReceiver NOISY = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (AudioManager.ACTION_AUDIO_BECOMING_NOISY.equals(intent.getAction())) unplugged();
        }
    };
    private static final AudioDeviceCallback DEVICES = new AudioDeviceCallback() {
        @Override public void onAudioDevicesAdded(AudioDeviceInfo[] added) { plugged(added); }
    };
    private static final Application.ActivityLifecycleCallbacks SEEN = new Application.ActivityLifecycleCallbacks() {
        @Override public void onActivityStarted(Activity activity) { seen(activity, true); }
        @Override public void onActivityStopped(Activity activity) { seen(activity, false); }
        @Override public void onActivityCreated(Activity activity, Bundle state) {}
        @Override public void onActivityResumed(Activity activity) {}
        @Override public void onActivityPaused(Activity activity) {}
        @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) {}
        @Override public void onActivityDestroyed(Activity activity) {}
    };

    /* ---- What the program asks for: any thread --------------------------------------------------- */

    /** For as long as the process lives: there is nothing to it while the program is silent. */
    private static boolean begin(Context context) {
        if (sManager != null) return true;
        sManager = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
        if (sManager == null) return false;
        sPlaysAway = playsAway(context);
        context.registerReceiver(NOISY, new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY));
        sManager.registerAudioDeviceCallback(DEVICES, new Handler(Looper.getMainLooper()));
        if (context instanceof Application) ((Application) context).registerActivityLifecycleCallbacks(SEEN);
        return true;
    }

    /** The program says in its manifest that its sound goes on in the background: a service of the kind "mediaPlayback". */
    private static boolean playsAway(Context context) {
        try {
            final PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), PackageManager.GET_SERVICES);
            if (info.services == null) return false;
            for (ServiceInfo s : info.services) {
                if (Build.VERSION.SDK_INT < 29 ? s.name.equals("org.lunivect.platform.LnvMediaPlaybackService")
                                               : (s.getForegroundServiceType() & ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK) != 0) {
                    return true;
                }
            }
        } catch (PackageManager.NameNotFoundException e) {            /* our own name */
            return false;
        }
        return false;
    }

    public static synchronized boolean watch(Context context, long watch) {
        if (!begin(context)) return false;
        sWatches.add(watch);
        if (sAway) nativeHeard(watch, AWAY);
        return true;
    }

    public static synchronized void unwatch(long watch) {
        sWatches.remove(Long.valueOf(watch));
    }

    /** False: somebody has it who does not give it away, a call. */
    public static synchronized boolean activate(boolean on) {
        if (sManager == null) return !on;
        sWanted = on;
        if (!on) {
            giveBack();
            return true;
        }
        if (sAmbient || sFocus == OURS) return true;
        if (sRequest == null) {
            sRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setWillPauseWhenDucked(false)
                    .setOnAudioFocusChangeListener(FOCUS, new Handler(Looper.getMainLooper())).build();
        }
        if (sManager.requestAudioFocus(sRequest) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return false;
        sFocus = OURS;
        return true;
    }

    private static void giveBack() {
        if (sFocus != FREE) sManager.abandonAudioFocusRequest(sRequest);
        sFocus = FREE;
    }

    /** True: sound that may be heard along with that of others, and does not ask. While it plays, too: from then on it asks, or gives back what it
     * has. If somebody has taken it for a moment nothing changes until that is over. */
    public static synchronized void ambient(boolean on) {
        if (sAmbient == on) return;
        sAmbient = on;
        if (sManager == null || !sWanted || sFocus == WAITING) return;
        if (on) giveBack();
        else if (!activate(true)) new Handler(Looper.getMainLooper()).post(new Runnable() { @Override public void run() { refused(); } });
    }

    /** Somebody has it for a moment, and it will come back. */
    public static synchronized boolean waits() {
        return sFocus == WAITING;
    }

    /** The program makes its sound without Lunivect, and nobody else asks for it. */
    public static synchronized void instead(Context context, boolean plays) {
        if (sWatches.isEmpty() && begin(context)) activate(plays);
    }

    public static synchronized void listen(Listener listener) {
        sListener = listener;
    }

    /* ---- What the system says: the main thread ---------------------------------------------------- */

    private static void tell(int what) {
        for (long w : sWatches) nativeHeard(w, what);
        if (sListener != null) sListener.heard(what);
    }

    private static synchronized void changed(int change) {
        if (sFocus == FREE) return;                                   /* on its way before we gave it back */
        if (change == AudioManager.AUDIOFOCUS_GAIN) {
            final boolean was = sFocus == WAITING;
            sFocus = OURS;
            if (sAmbient) giveBack();
            if (was) tell(GO_ON);
        } else if (change == AudioManager.AUDIOFOCUS_LOSS) {
            sFocus = FREE;
            sWanted = false;
            tell(LOST);
        } else if (change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT && sFocus == OURS) {
            sFocus = WAITING;
            tell(TAKEN);
        }
    }

    /** It had not asked until now, and somebody has it who does not give it away. */
    private static synchronized void refused() {
        if (sWanted && !sAmbient && sFocus == FREE) tell(TAKEN);
    }

    private static synchronized void unplugged() {
        tell(UNPLUGGED);
    }

    private static synchronized void plugged(AudioDeviceInfo[] added) {
        if (!sKnowsDevices) {                                         /* the first time it lists what has been there all along */
            sKnowsDevices = true;
            return;
        }
        for (AudioDeviceInfo d : added) {
            if (!d.isSink()) continue;
            tell(PLUGGED);
            return;
        }
    }

    /** An activity that is not known here when it goes was seen before the program had any sound. */
    private static synchronized void seen(Activity activity, boolean now) {
        sSeen.remove(activity);
        if (now) sSeen.add(activity);
        if (sPlaysAway || (now ? !sAway : sAway || !sSeen.isEmpty() || activity.isChangingConfigurations())) return;
        sAway = !now;
        tell(now ? FRONT : AWAY);
    }
}
