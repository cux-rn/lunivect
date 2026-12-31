package org.lunivect.devicetest;

import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.icu.text.BreakIterator;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.PowerManager;
import android.os.SystemClock;
import android.text.Editable;
import android.text.InputType;
import android.text.Selection;
import android.util.DisplayMetrics;
import android.view.Display;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityManager;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.TextView;
import androidx.core.content.FileProvider;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * What device.h asks for. The program runs on a thread of its own; everything here is done on the main thread, in the order in which it was
 * asked for. Only what has an answer is waited for, and never for long: the main thread may be waiting for the program.
 */
final class SystemSide {
    /* How it went: the first byte of an answer. As in device_android.c. */
    static final byte OK = 0, UNSUPPORTED = 1, PRECONDITION = 2, NOT_FOUND = 3, FAILED = 4;

    private static final long PATIENCE_MS = 3000;

    private interface Question {
        byte[] answer();
    }

    private final DeviceTestActivity activity;
    private TextView words;
    private EditText plain;                  /* a text field of the system's, to compare with */
    private InputConnection plainConnection;
    private final Fingers fingers = new Fingers();
    private final SoundSide sound;

    SystemSide(DeviceTestActivity activity) {
        this.activity = activity;
        sound = new SoundSide(activity);
    }

    static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }

    private static byte[] say(byte how, String text) {
        final byte[] t = utf8(text), out = new byte[t.length + 1];
        out[0] = how;
        System.arraycopy(t, 0, out, 1, t.length);
        return out;
    }

    private static byte[] say(byte how) {
        return new byte[] {how};
    }

    /** On the main thread; waits for the answer. */
    private byte[] wait(Question q) {
        final byte[][] out = {say(FAILED)};
        final CountDownLatch done = new CountDownLatch(1);
        activity.runOnUiThread(() -> {
            out[0] = q.answer();
            done.countDown();
        });
        try {
            if (!done.await(PATIENCE_MS, TimeUnit.MILLISECONDS)) return say(FAILED);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return say(FAILED);
        }
        return out[0];
    }

    /** On the main thread, some time soon. */
    private byte[] soon(Runnable r) {
        activity.runOnUiThread(r);
        return say(OK);
    }

    byte[] ask(String what, String text, float[] at) {
        switch (what) {
        case "read": return wait(this::read);
        case "folder": {
            final File f = activity.getExternalFilesDir(null);
            return f != null ? say(OK, f.getPath()) : say(FAILED);
        }
        case "share": return soon(() -> share(text));
        case "words": return soon(() -> words(text));
        case "turn": return soon(() -> activity.setRequestedOrientation(
                at[0] != 0 ? ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT));
        case "touch": return soon(() -> fingers.go((int) at[0], at));
        case "picking": return wait(() -> say(activity.came() ? OK : FAILED));
        case "pick": return wait(() -> say(activity.expect(text.isEmpty() ? null : ours(text)) ? OK : FAILED));
        case "open-with": return soon(() -> activity.startActivity(new Intent(Intent.ACTION_VIEW, ours(text), activity, DeviceTestActivity.class)));
        case "sound": return wait(() -> say(sound.say(text) ? OK : FAILED));
        case "playing": return wait(() -> {
            final String now = sound.playing();
            return now != null ? say(OK, now) : say(NOT_FOUND);
        });
        case "typed": return wait(this::typed);
        case "listens": return say(((AccessibilityManager) activity.getSystemService(Context.ACCESSIBILITY_SERVICE)).isTouchExplorationEnabled() ? OK : NOT_FOUND);
        case "plain": return wait(() -> plainBegin());
        case "plain-set": return soon(() -> plainSet(text));
        case "plain-end": return soon(this::plainEnd);
        case "insert":
        case "mark":
        case "unmark":
        case "delete":
        case "press-delete":
        case "replace":
        case "select": return soon(() -> type(what, text, (int) at[0], (int) at[1]));
        default: return say(UNSUPPORTED);
        }
    }

    /* ==== What it is ========================================================================== */

    private byte[] read() {
        final StringBuilder out = new StringBuilder();
        final Display display = Build.VERSION.SDK_INT >= 30 ? activity.getDisplay() : activity.getWindowManager().getDefaultDisplay();
        final PowerManager power = activity.getSystemService(PowerManager.class);
        final boolean simulated = Build.HARDWARE.equals("ranchu") || Build.HARDWARE.equals("goldfish");
        final int heat = Build.VERSION.SDK_INT >= 29 && power != null ? power.getCurrentThermalStatus() : 0;
        String commit = "";
        float best = 0;
        int width = 0, height = 0;
        try {
            final Bundle more = activity.getPackageManager().getApplicationInfo(activity.getPackageName(), PackageManager.GET_META_DATA).metaData;
            /* Digits alone are a number to the system. */
            if (more != null && more.get("org.lunivect.commit") != null) commit = String.valueOf(more.get("org.lunivect.commit"));
        } catch (PackageManager.NameNotFoundException e) {
            commit = "?";
        }
        if (display != null) {
            for (Display.Mode m : display.getSupportedModes()) best = Math.max(best, m.getRefreshRate());
            width = display.getMode().getPhysicalWidth();
            height = display.getMode().getPhysicalHeight();
        }
        out.append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(simulated ? "（模拟器）" : "（真机）").append('\n');
        out.append("Android ").append(Build.VERSION.RELEASE).append("（API ").append(Build.VERSION.SDK_INT).append("）\n");
        out.append(activity.getResources().getConfiguration().isScreenWideColorGamut() ? "P3" : "sRGB").append('\n');
        out.append(commit).append('\n');
        out.append(heat == PowerManager.THERMAL_STATUS_NONE ? "正常" : heat <= PowerManager.THERMAL_STATUS_MODERATE ? "微热"
                : heat == PowerManager.THERMAL_STATUS_SEVERE ? "热" : "过热").append('\n');
        out.append(width).append(' ').append(height).append(' ').append(density()).append(' ').append(Math.round(best)).append(' ');
        out.append(power != null && power.isPowerSaveMode() ? 1 : 0).append(' ').append(heat >= PowerManager.THERMAL_STATUS_SEVERE ? 1 : 0).append(' ');
        out.append(simulated ? 1 : 0).append('\n');
        return say(OK, out.toString());
    }

    private float density() {
        final DisplayMetrics m = activity.getResources().getDisplayMetrics();
        return m.density;
    }

    private Uri ours(String path) {
        return FileProvider.getUriForFile(activity, "org.lunivect.devicetest.files", new File(path));
    }

    private void share(String path) {
        final Uri uri = ours(path);
        final Intent send = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, uri)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        activity.startActivity(Intent.createChooser(send, null));
    }

    private void words(String text) {
        if (words != null) ((ViewGroup) words.getParent()).removeView(words);
        words = null;
        if (text.isEmpty()) return;
        words = new TextView(activity);
        words.setText(text);
        words.setTextColor(Color.WHITE);
        words.setBackgroundColor(0xff903020);
        words.setGravity(Gravity.CENTER);
        words.setPadding(40, 40, 40, 40);
        activity.addContentView(words, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
    }

    /* ==== Fingers ============================================================================= */

    /** at: what (DT_TOUCH_*), then x and y of each finger, in DIP of the window. */
    private final class Fingers {
        private final float[] x = new float[2], y = new float[2];
        private long down, clock;

        private MotionEvent event(int action, int count, long when, float part, float[] at) {
            final MotionEvent.PointerProperties[] who = new MotionEvent.PointerProperties[count];
            for (int i = 0; i < count; ++i) {
                who[i] = new MotionEvent.PointerProperties();
                who[i].id = i;
                who[i].toolType = MotionEvent.TOOL_TYPE_FINGER;
            }
            return MotionEvent.obtain(down, when, action, count, who, places(count, part, at), 0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
        }

        private MotionEvent.PointerCoords[] places(int count, float part, float[] at) {
            final MotionEvent.PointerCoords[] where = new MotionEvent.PointerCoords[count];
            final float scale = density();
            for (int i = 0; i < count; ++i) {
                where[i] = new MotionEvent.PointerCoords();
                where[i].x = (x[i] + (at[1 + 2 * i] - x[i]) * part) * scale;
                where[i].y = (y[i] + (at[2 + 2 * i] - y[i]) * part) * scale;
                where[i].pressure = 1;
                where[i].size = 0.1f;
            }
            return where;
        }

        private void send(MotionEvent e) {
            activity.dispatchTouchEvent(e);
            e.recycle();
        }

        void go(int what, float[] at) {
            final int count = (at.length - 1) / 2;
            /* A movement of a third of a second that has just been: everything of it is told at once. */
            if (what == 0) down = clock = SystemClock.uptimeMillis() - 400;
            else clock += 16;
            switch (what) {
            case 0:
                send(event(MotionEvent.ACTION_DOWN, 1, clock, 1, at));
                if (count > 1) send(event(MotionEvent.ACTION_POINTER_DOWN | 1 << MotionEvent.ACTION_POINTER_INDEX_SHIFT, 2, clock, 1, at));
                break;
            case 1: {                        /* a display of 60 with a sensor of 240: four places in one event */
                final MotionEvent e = event(MotionEvent.ACTION_MOVE, count, clock - 12, 0.25f, at);
                for (int i = 2; i <= 4; ++i) e.addBatch(clock - 16 + 4 * i, places(count, i / 4f, at), 0);
                send(e);
                break;
            }
            case 2:
                if (count > 1) send(event(MotionEvent.ACTION_POINTER_UP | 1 << MotionEvent.ACTION_POINTER_INDEX_SHIFT, 2, clock, 1, at));
                send(event(MotionEvent.ACTION_UP, 1, clock, 1, at));
                break;
            default: send(event(MotionEvent.ACTION_CANCEL, count, clock, 1, at)); break;
            }
            for (int i = 0; i < count; ++i) {
                x[i] = at[1 + 2 * i];
                y[i] = at[2 + 2 * i];
            }
        }
    }

    /* ==== Typing ============================================================================== */

    private InputConnection connection() {
        return plain != null ? plainConnection : activity.connection();
    }

    private static int units(String s, int at) {
        int to = Math.max(0, Math.min(at, s.length()));
        if (to > 0 && to < s.length() && Character.isSurrogatePair(s.charAt(to - 1), s.charAt(to))) to--;       /* never half a pair */
        return utf8(whole(s.substring(0, to))).length;
    }

    /** Random edits can leave half a pair, which the program has as U+FFFD; Java would write a question mark. */
    private static String whole(String s) {
        final StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); ++i) {
            final char c = s.charAt(i);
            if (i + 1 < s.length() && Character.isSurrogatePair(c, s.charAt(i + 1))) out.append(c).append(s.charAt(++i));
            else out.append(Character.isSurrogate(c) ? '\uFFFD' : c);
        }
        return out.toString();
    }

    /** What is selected, and what is composed (-1: nothing), in bytes; then the text. */
    private byte[] typed() {
        final InputConnection c = connection();
        if (c == null) return say(PRECONDITION);
        final Editable e = plain != null ? plain.getText() : ((BaseInputConnection) c).getEditable();
        final String s = e.toString();
        final int from = Selection.getSelectionStart(e), to = Selection.getSelectionEnd(e);
        final int a = BaseInputConnection.getComposingSpanStart(e), b = BaseInputConnection.getComposingSpanEnd(e);
        final boolean composed = a >= 0 && b >= 0 && a != b;
        return say(OK, units(s, Math.min(from, to)) + " " + units(s, Math.max(from, to)) + " " + (composed ? units(s, Math.min(a, b)) : -1) + " "
                + (composed ? units(s, Math.max(a, b)) : -1) + "\n" + whole(s));
    }

    private void type(String what, String text, int from, int to) {
        final InputConnection c = connection();
        if (c == null) return;
        final Editable e = plain != null ? plain.getText() : ((BaseInputConnection) c).getEditable();
        if (left != null && left.equals(e.toString()) && leftFrom != BaseInputConnection.getComposingSpanStart(e)) {
            Log.w("lnv-test", "the keyboard of this device has ended a composition that is not its own: " + leftFrom);
        }
        typeNow(c, e, what, text, from, to);
        left = e.toString();
        leftFrom = BaseInputConnection.getComposingSpanStart(e);
    }

    private String left;                     /* what the last call has left; the keyboard of the device is there, too, and does what it does */
    private int leftFrom;

    private void typeNow(InputConnection c, Editable e, String what, String text, int from, int to) {
        switch (what) {
        case "insert": {
            final int type = plain != null ? InputType.TYPE_CLASS_TEXT : activity.editor().inputType;
            if (text.equals("\n") && (type & InputType.TYPE_TEXT_FLAG_MULTI_LINE) == 0) {
                c.performEditorAction(activity.editor().imeOptions & EditorInfo.IME_MASK_ACTION);
            } else {
                c.commitText(text, 1);
            }
            break;
        }
        case "mark": c.setComposingText(text, 1); break;
        case "unmark": c.finishComposingText(); break;
        case "delete": {                     /* a keyboard says itself how much, and takes a selection away by writing nothing over it */
            final int a = Selection.getSelectionStart(e), b = Selection.getSelectionEnd(e);
            if (a != b) {
                c.commitText("", 1);
            } else if (a > 0) {
                final BreakIterator it = BreakIterator.getCharacterInstance();
                it.setText(e.toString());
                c.deleteSurroundingText(a - it.preceding(a), 0);
            }
            break;
        }
        case "press-delete":
            c.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_DEL));
            c.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_DEL));
            break;
        case "replace":
            c.beginBatchEdit();
            c.finishComposingText();
            c.setComposingRegion(from == to ? 0 : from, from == to ? e.length() : to);
            c.commitText(text, 1);
            c.endBatchEdit();
            break;
        default: c.setSelection(Math.min(from, e.length()), Math.min(to, e.length())); break;
        }
    }

    private byte[] plainBegin() {
        final EditorInfo info = new EditorInfo();
        final InputMethodManager keyboard = activity.getSystemService(InputMethodManager.class);
        plainEnd();
        plain = new EditText(activity);
        plain.setBackgroundColor(Color.WHITE);
        plain.setTextColor(Color.BLACK);
        plain.setSingleLine();
        activity.addContentView(plain, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        plain.requestFocus();
        plainConnection = plain.onCreateInputConnection(info);
        if (plainConnection == null) {
            plainEnd();
            return say(FAILED);
        }
        keyboard.showSoftInput(plain, 0);
        return say(OK);
    }

    private void plainSet(String text) {
        if (plain == null) return;
        plain.setText(text);
        plain.setSelection(plain.length());
    }

    private void plainEnd() {
        if (plain == null) return;
        activity.getSystemService(InputMethodManager.class).hideSoftInputFromWindow(plain.getWindowToken(), 0);
        ((ViewGroup) plain.getParent()).removeView(plain);
        plain = null;
        plainConnection = null;
    }
}
