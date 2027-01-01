package org.lunivect.devicetest;

import android.app.Activity;
import android.app.NotificationManager;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaMetadata;
import android.media.session.MediaController;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import org.lunivect.audio.LnvAudioFocus;
import org.lunivect.platform.LnvMediaSession;

/** For the self-test: a call and another player, as the system sees them, and what it shows of ours. The main thread. */
final class SoundSide {
    private final Activity activity;
    private AudioFocusRequest other;

    SoundSide(Activity activity) {
        this.activity = activity;
    }

    boolean say(String what) {
        final AudioManager manager = activity.getSystemService(AudioManager.class);
        switch (what) {
        case "call": return ask(manager, AudioManager.AUDIOFOCUS_GAIN_TRANSIENT);
        case "player": return ask(manager, AudioManager.AUDIOFOCUS_GAIN);
        case "voice": return ask(manager, AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK);
        case "call-over":
            if (other == null) return false;
            manager.abandonAudioFocusRequest(other);
            other = null;
            return true;
        case "unplug":                                         /* only the system may say that */
            try {
                final Method m = LnvAudioFocus.class.getDeclaredMethod("unplugged");
                m.setAccessible(true);
                m.invoke(null);
                return true;
            } catch (ReflectiveOperationException e) {
                return false;
            }
        case "pause":
        case "play": {
            final MediaController c = ours();
            if (c == null) return false;
            if (what.equals("play")) c.getTransportControls().play();
            else c.getTransportControls().pause();
            return true;
        }
        default: return false;
        }
    }

    private boolean ask(AudioManager manager, int how) {
        if (other != null) manager.abandonAudioFocusRequest(other);
        other = new AudioFocusRequest.Builder(how).setOnAudioFocusChangeListener(change -> {})
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build()).build();
        return manager.requestAudioFocus(other) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
    }

    /** From outside, as the lock screen has it. */
    private MediaController ours() {
        try {
            final Field f = LnvMediaSession.class.getDeclaredField("sSession");
            f.setAccessible(true);
            final MediaSession s = (MediaSession) f.get(null);
            return s != null ? new MediaController(activity, s.getSessionToken()) : null;
        } catch (ReflectiveOperationException e) {
            return null;
        }
    }

    /** '+' if it moves on, '-' if not, and the title; null: there is nothing, or no notification to see it on. */
    String playing() {
        final MediaController c = ours();
        final PlaybackState state = c != null ? c.getPlaybackState() : null;
        final MediaMetadata m = c != null ? c.getMetadata() : null;
        final String title = m != null ? m.getString(MediaMetadata.METADATA_KEY_TITLE) : null;
        if (state == null || title == null || activity.getSystemService(NotificationManager.class).getActiveNotifications().length == 0) return null;
        return (state.getState() == PlaybackState.STATE_PLAYING && state.getPlaybackSpeed() > 0 ? "+" : "-") + title;
    }
}
