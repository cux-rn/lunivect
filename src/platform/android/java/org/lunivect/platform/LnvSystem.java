/*
 * Lunivect Platform - what the window and the system do for a program on Android: for src/platform/android_system.c and android_files.c
 * (RFC-0025 section 7 and 9, RFC-0032 section 2).
 * SPDX-License-Identifier: MIT
 *
 * The program runs on a thread of its own. It never waits for the main thread of Java, which can be waiting for it: what has to happen there
 * is posted, and what comes of it goes back with nativeTell.
 */
package org.lunivect.platform;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ProviderInfo;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.ColorSpace;
import android.graphics.ImageDecoder;
import android.graphics.drawable.ColorDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.text.Editable;
import android.text.Html;
import android.text.Selection;
import android.text.SpanWatcher;
import android.text.Spannable;
import android.text.Spanned;
import android.text.method.TextKeyListener;
import android.view.Display;
import android.view.KeyEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.InputMethodManager;
import android.webkit.MimeTypeMap;

import androidx.activity.ComponentActivity;
import androidx.activity.result.ActivityResult;
import androidx.activity.result.ActivityResultCallback;
import androidx.activity.result.ActivityResultLauncher;
import androidx.activity.result.contract.ActivityResultContracts;
import androidx.core.util.Consumer;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;

import com.google.androidgamesdk.gametextinput.InputConnection;

import org.lunivect.audio.LnvAudioFocus;

public final class LnvSystem {
    /* What nativeTell says, and what the functions return; both as in src/platform/android_parts.h. */
    private static final int TELL_CLIPBOARD = 1, TELL_CHOSEN = 2, TELL_OPEN = 3, TELL_NOT_OPENED = 4, TELL_SOUND = 5, TELL_MEDIA = 6,
        TELL_COLOR = 7;
    private static final int OK = 0, NOT_FOUND = -1, DENIED = -2, IO = -3, BUSY = -4, UNSUPPORTED = -5, TOO_BIG = -6, NO_MEMORY = -7;

    private static final String TOLD = "org.lunivect.told";

    private LnvSystem() {}

    /** Any thread. Nobody hears it if the activity has got another program, or none. */
    private static native void nativeTell(long bridge, int what, int value, byte[] text);

    /* ---- The activity: all of it on the main thread --------------------------------------------- */

    private static Activity sActivity;
    private static long sBridge;
    private static ClipboardManager sClipboard;
    private static long sClipTime = -1;                       /* of what was copied last, as far as the program knows; -1: it has not looked */
    private static ActivityResultLauncher<Intent> sChooser;

    private static final ClipboardManager.OnPrimaryClipChangedListener COPIED = new ClipboardManager.OnPrimaryClipChangedListener() {
        @Override public void onPrimaryClipChanged() { look(); }
    };
    /* A program that is not in front is not told what others copy. */
    private static final ViewTreeObserver.OnWindowFocusChangeListener FOCUS = new ViewTreeObserver.OnWindowFocusChangeListener() {
        @Override public void onWindowFocusChanged(boolean focused) { if (focused) look(); }
    };
    private static final Consumer<Intent> INTENTS = new Consumer<Intent>() {
        @Override public void accept(Intent intent) { open(intent); }
    };
    private static final ActivityResultCallback<ActivityResult> CHOSEN = new ActivityResultCallback<ActivityResult>() {
        @Override public void onActivityResult(ActivityResult result) { chosen(result); }
    };

    /* The sound knows what to do about it by itself: this is only so that the program hears of it. */
    private static final LnvAudioFocus.Listener SOUND = new LnvAudioFocus.Listener() {
        @Override public void heard(int what) {
            switch (what) {                                   /* as in LnvMobileAudio_ */
            case LnvAudioFocus.TAKEN:
            case LnvAudioFocus.LOST: tell(TELL_SOUND, 0, null); break;
            case LnvAudioFocus.GO_ON: tell(TELL_SOUND, 2, null); break;
            case LnvAudioFocus.UNPLUGGED: tell(TELL_SOUND, 3, null); break;
            case LnvAudioFocus.PLUGGED: tell(TELL_SOUND, 4, null); break;
            default: break;
            }
        }
    };

    public static void begin(final Activity activity, final long bridge) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (sActivity != null) detach();
                if (activity.isDestroyed()) return;
                attach(activity, bridge);
            }
        });
    }

    public static void end(final long bridge) {
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() { if (sActivity != null && sBridge == bridge) detach(); }
        });
    }

    private static void attach(Activity activity, long bridge) {
        sActivity = activity;
        sBridge = bridge;
        sClipTime = -1;
        sClipboard = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
        if (sClipboard != null) sClipboard.addPrimaryClipChangedListener(COPIED);
        activity.getWindow().getDecorView().getViewTreeObserver().addOnWindowFocusChangeListener(FOCUS);
        if (activity.hasWindowFocus()) look();
        if (activity instanceof ComponentActivity) {
            final ComponentActivity a = (ComponentActivity) activity;
            sChooser = a.getActivityResultRegistry().register("org.lunivect.files", new ActivityResultContracts.StartActivityForResult(), CHOSEN);
            a.addOnNewIntentListener(INTENTS);
        }
        LnvAudioFocus.listen(SOUND);
        watchLight();
        sTyped = surface(activity.getWindow().getDecorView());
        sTyping = typing(sTyped);
        if (sTyping != null) sTyped.setOnKeyListener(KEYS);
        open(activity.getIntent());
    }

    private static void detach() {
        final Activity activity = sActivity;
        sActivity = null;
        LnvAudioFocus.listen(null);
        watchLight();
        sTyped = null;
        sTyping = null;
        if (sClipboard != null) sClipboard.removePrimaryClipChangedListener(COPIED);
        sClipboard = null;
        activity.getWindow().getDecorView().getViewTreeObserver().removeOnWindowFocusChangeListener(FOCUS);
        if (activity instanceof ComponentActivity) ((ComponentActivity) activity).removeOnNewIntentListener(INTENTS);
        if (sChooser != null) sChooser.unregister();
        sChooser = null;
    }

    /** Whether the sound of this program goes with that of others: it does not ask for its turn then. Any thread. */
    public static void ambient(boolean on) {
        LnvAudioFocus.ambient(on);
    }

    /** Somebody has pressed a button of LnvMediaSession. The main thread. */
    static void media(int cmd, byte[] value) {
        tell(TELL_MEDIA, cmd, value);
    }

    private static void tell(int what, int value, byte[] text) {
        if (sActivity != null) nativeTell(sBridge, what, value, text);
    }

    /** One text after the other, each with a zero behind it. */
    private static byte[] list(List<String> all) {
        final StringBuilder b = new StringBuilder();
        for (String s : all) b.append(s).append('\0');
        return b.toString().getBytes(StandardCharsets.UTF_8);
    }

    /** Somebody opens something with this program. The same intent is there again when the activity is made again. */
    private static void open(Intent intent) {
        final ArrayList<String> one = new ArrayList<>();
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction()) || intent.getData() == null) return;
        if ((intent.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) != 0) return;
        try {
            if (intent.getBooleanExtra(TOLD, false)) return;
            intent.putExtra(TOLD, true);
        } catch (RuntimeException e) {                        /* extras of a class that is not here */
            return;
        }
        one.add(intent.getData().toString());
        tell(TELL_OPEN, 0, list(one));
    }

    /* ---- Typing ---------------------------------------------------------------------------------- */

    private static View sTyped;                               /* where it happens, */
    private static InputConnection sTyping;                   /* and with what; NULL: GameTextInput is not there */
    private static boolean sMoved;

    private static View surface(View v) {
        if (v instanceof SurfaceView) return v;
        if (v instanceof ViewGroup) {
            for (int i = 0; i < ((ViewGroup) v).getChildCount(); ++i) {
                final View found = surface(((ViewGroup) v).getChildAt(i));
                if (found != null) return found;
            }
        }
        return null;
    }

    /** GameActivity does not give it to anybody. */
    private static InputConnection typing(View v) {
        for (Class<?> c = v != null ? v.getClass() : null; c != null && c != SurfaceView.class; c = c.getSuperclass()) {
            for (Field f : c.getDeclaredFields()) {
                if (f.getType() != InputConnection.class) continue;
                try {
                    f.setAccessible(true);
                    return (InputConnection) f.get(v);
                } catch (IllegalAccessException | RuntimeException e) {
                    return null;
                }
            }
        }
        return null;
    }

    /* GameTextInput tells of an edit when it ends, and nothing when a keyboard only moves the caret, as with a finger on the space bar. The
     * caret of the program follows a moment later, when the keyboard is done with what it does now. */
    private static final Runnable TELL_MOVED = new Runnable() {
        @Override public void run() {
            sMoved = false;
            if (sTyping != null) sTyping.endBatchEdit();
        }
    };
    private static final SpanWatcher MOVED = new SpanWatcher() {
        @Override public void onSpanAdded(Spannable text, Object what, int start, int end) { moved(what); }
        @Override public void onSpanRemoved(Spannable text, Object what, int start, int end) {}
        @Override public void onSpanChanged(Spannable text, Object what, int a, int b, int c, int d) { moved(what); }

        private void moved(Object what) {
            if (sMoved || sTyped == null || (what != Selection.SELECTION_START && what != Selection.SELECTION_END)) return;
            sMoved = sTyped.post(TELL_MOVED);
        }
    };

    /** The keyboard has got another text, and nothing watches that yet. The main thread. */
    public static void typing() {
        final Editable text = sTyping != null ? sTyping.getEditable() : null;
        if (text != null && text.getSpanStart(MOVED) < 0) text.setSpan(MOVED, 0, text.length(), Spanned.SPAN_INCLUSIVE_INCLUSIVE);
    }

    /* GameTextInput takes one code point away for the key that deletes, of a flag or a family only a part. Many keyboards send that key.
     * The fields of the system know how much goes; everything else is left to GameTextInput. */
    private static final View.OnKeyListener KEYS = new View.OnKeyListener() {
        @Override public boolean onKey(View view, int code, KeyEvent event) {
            final InputConnection to = sTyping;
            if (to == null || !to.getSoftKeyboardActive()) return false;       /* nobody types */
            if ((code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_FORWARD_DEL) && event.getAction() == KeyEvent.ACTION_DOWN) {
                final Editable text = to.getEditable();
                final TextKeyListener rules = TextKeyListener.getInstance(false, TextKeyListener.Capitalize.NONE);
                if (Selection.getSelectionStart(text) < 0) Selection.setSelection(text, text.length());
                to.finishComposingText();
                if (code == KeyEvent.KEYCODE_DEL ? rules.backspace(view, text, code, event) : rules.forwardDelete(view, text, code, event)) {
                    final InputMethodManager keyboard = (InputMethodManager) view.getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
                    to.endBatchEdit();                                         /* this tells the program */
                    keyboard.updateSelection(view, Selection.getSelectionStart(text), Selection.getSelectionEnd(text), -1, -1);
                    to.restartInput();
                    return true;
                }
            }
            return to.onKey(view, code, event);
        }
    };

    /* ---- What the display can show ---------------------------------------------------------------- */

    /* Lunivect is compiled for Android 14 and later: what came after that is called by its name. */
    private static final Method ASK = later(35, SurfaceView.class, "setDesiredHdrHeadroom", float.class);
    private static final Method BEST = later(36, Display.class, "getHighestHdrSdrRatio");

    private static volatile boolean sColor;                   /* somebody wants to know */
    private static Display sLight;                            /* what is listened to */
    private static Object sBrighter;                          /* with this; not its type, which Android before 14 does not take here */

    private static Method later(int since, Class<?> of, String name, Class<?>... with) {
        if (Build.VERSION.SDK_INT < since) return null;
        try {
            return of.getMethod(name, with);
        } catch (NoSuchMethodException e) {
            return null;
        }
    }

    private static Object call(Method m, Object on, Object... with) {
        try {
            return m.invoke(on, with);
        } catch (IllegalAccessException | InvocationTargetException e) {
            return null;
        }
    }

    @SuppressWarnings("deprecation")
    private static Display display(Activity activity) {
        return Build.VERSION.SDK_INT >= 30 ? activity.getDisplay() : activity.getWindowManager().getDefaultDisplay();
    }

    /**
     * Whether it has more colours than sRGB; whether it says how bright it is and can be asked for more; how many times as bright as white
     * it can be now; and at best, 0: it does not say. Null: there is no display. From then on TELL_COLOR says when that changes. Any thread.
     */
    public static float[] color(final Activity activity) {
        final Display d = display(activity);
        if (d == null) return null;
        final boolean bright = ASK != null && d.isHdrSdrRatioAvailable();
        final Object best = bright && BEST != null ? call(BEST, d) : null;
        if (!sColor) {
            sColor = true;
            activity.runOnUiThread(new Runnable() {
                @Override public void run() { watchLight(); }
            });
        }
        return new float[] {d.isWideColorGamut() ? 1 : 0, bright ? 1 : 0, bright ? d.getHdrSdrRatio() : 1, best instanceof Float ? (Float) best : 0};
    }

    /** On the main thread, and when there is another activity, or none. */
    @SuppressWarnings("unchecked")
    private static void watchLight() {
        if (ASK == null) return;
        if (sLight != null) sLight.unregisterHdrSdrRatioChangedListener((java.util.function.Consumer<Display>) sBrighter);
        sLight = sColor && sActivity != null ? display(sActivity) : null;
        if (sLight != null && !sLight.isHdrSdrRatioAvailable()) sLight = null;
        if (sLight == null) return;
        if (sBrighter == null) {
            sBrighter = new java.util.function.Consumer<Display>() {
                @Override public void accept(Display d) { tell(TELL_COLOR, 0, null); }
            };
        }
        sLight.registerHdrSdrRatioChangedListener(sActivity.getMainExecutor(), (java.util.function.Consumer<Display>) sBrighter);
    }

    /** As much light above white as there is, or none. The view keeps it for its next surface. */
    public static void headroom(final Activity activity, final boolean on) {
        if (ASK == null) return;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                final View v = surface(activity.getWindow().getDecorView());
                final Display d = display(activity);
                final Object best = BEST != null && d != null ? call(BEST, d) : null;
                if (v != null) call(ASK, v, on ? (best instanceof Float ? Math.max(1f, (Float) best) : 10000f) : 1f);
            }
        });
    }

    /* ---- The window ------------------------------------------------------------------------------ */

    public static void keepAwake(final Activity activity, final boolean on) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (on) activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                else activity.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            }
        });
    }

    @SuppressWarnings("deprecation")
    public static void fullscreen(final Activity activity, final boolean on) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                final Window window = activity.getWindow();
                if (Build.VERSION.SDK_INT >= 30) {
                    final WindowInsetsController c = window.getInsetsController();
                    if (c == null) return;
                    c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                    if (on) c.hide(WindowInsets.Type.systemBars());
                    else c.show(WindowInsets.Type.systemBars());
                } else {
                    final int bars = View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
                    final View decor = window.getDecorView();
                    decor.setSystemUiVisibility(on ? decor.getSystemUiVisibility() | bars : decor.getSystemUiVisibility() & ~bars);
                }
            }
        });
    }

    /** What is seen before the first frame and while the screen turns; the clock and the buttons of the system go with it. */
    @SuppressWarnings("deprecation")
    public static void background(final Activity activity, final int color, final boolean dark) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                final Window window = activity.getWindow();
                if (window == null) return;
                window.setBackgroundDrawable(new ColorDrawable(color));
                /* Match opaque system bars to the window background so light/dark bar icons stay legible (KI-2411);
                 * leave transparent bars alone for edge-to-edge apps, and Android 15+ ignores these automatically. */
                if (Color.alpha(window.getStatusBarColor()) != 0) window.setStatusBarColor(color);
                if (Color.alpha(window.getNavigationBarColor()) != 0) window.setNavigationBarColor(color);
                if (Build.VERSION.SDK_INT >= 30) {
                    final int light = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
                    final WindowInsetsController c = window.getInsetsController();
                    if (c != null) c.setSystemBarsAppearance(dark ? 0 : light, light);
                } else {
                    final int light = View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
                    final View decor = window.getDecorView();
                    decor.setSystemUiVisibility(dark ? decor.getSystemUiVisibility() & ~light : decor.getSystemUiVisibility() | light);
                }
            }
        });
    }

    public static void openUrl(final Activity activity, final String url) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
                } catch (ActivityNotFoundException | SecurityException e) {
                    tell(TELL_NOT_OPENED, 0, null);
                }
            }
        });
    }

    /* ---- The clipboard ----------------------------------------------------------------------------- */

    private static void look() {
        final ClipDescription d = sClipboard != null ? sClipboard.getPrimaryClipDescription() : null;
        final long time = d != null ? d.getTimestamp() : 0;
        final boolean news = sClipTime >= 0 && time != sClipTime;
        sClipTime = time;
        if (news) tell(TELL_CLIPBOARD, 0, null);
    }

    private static ClipboardManager clipboard(Context context) {
        return (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
    }

    /** The types of what is there, one in a line; null: nothing. The system tells nobody that we have asked. */
    public static String clipTypes(Context context) {
        final ClipboardManager m = clipboard(context);
        final ClipDescription d = m != null ? m.getPrimaryClipDescription() : null;
        final StringBuilder b = new StringBuilder();
        if (d == null) return null;
        for (int i = 0; i < d.getMimeTypeCount(); ++i) b.append(d.getMimeType(i)).append('\n');
        return b.toString();
    }

    private static InputStream stream(Context context, ClipData.Item item, String type) throws IOException {
        final ContentResolver from = context.getContentResolver();
        final Uri uri = item.getUri();
        final AssetFileDescriptor f;
        String[] types;
        if (uri == null) return null;
        types = from.getStreamTypes(uri, type);
        if (types == null || types.length == 0) {
            final String only = from.getType(uri);
            if (only == null || !ClipDescription.compareMimeTypes(only, type)) return null;
            f = from.openAssetFileDescriptor(uri, "r");
        } else {
            f = from.openTypedAssetFileDescriptor(uri, types[0], null);
        }
        return f != null ? f.createInputStream() : null;
    }

    private static byte[] all(InputStream in, int limit) throws IOException {
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] buf = new byte[65536];
        for (int n; (n = in.read(buf)) > 0; ) {
            if (out.size() > limit - n) throw new IllegalArgumentException();
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    /** What was copied, as `type`; null and the reason in why[0]: there is none. The user may be told that this program has looked. */
    public static byte[] clipGet(Context context, String type, int limit, int[] why) {
        final boolean plain = type.equals("text/plain"), html = type.equals("text/html");
        why[0] = NOT_FOUND;
        try {
            final ClipboardManager m = clipboard(context);
            final ClipData d = m != null ? m.getPrimaryClip() : null;
            final StringBuilder text = new StringBuilder();
            boolean any = false;
            if (d == null) return null;
            for (int i = 0; i < d.getItemCount(); ++i) {
                final ClipData.Item item = d.getItemAt(i);
                CharSequence s = html ? item.getHtmlText() : plain ? item.getText() : null;
                if (s == null && plain && item.getHtmlText() != null) s = Html.fromHtml(item.getHtmlText(), Html.FROM_HTML_MODE_COMPACT);
                if (s == null && plain && item.getUri() != null && !d.getDescription().hasMimeType("text/*")) s = item.getUri().toString();
                if (s == null) {
                    final InputStream in = stream(context, item, type);
                    if (in == null) continue;
                    try {
                        final byte[] got = all(in, limit);
                        if (!plain && !html) return got;
                        s = new String(got, StandardCharsets.UTF_8);
                    } finally {
                        in.close();
                    }
                }
                if (any) text.append('\n');
                text.append(s);
                any = true;
                if (html) break;
            }
            if (any) {
                final byte[] got = text.toString().getBytes(StandardCharsets.UTF_8);
                if (got.length <= limit) return got;
                why[0] = TOO_BIG;
            }
        } catch (IllegalArgumentException e) {
            why[0] = TOO_BIG;
        } catch (FileNotFoundException e) {
            why[0] = NOT_FOUND;
        } catch (SecurityException e) {
            why[0] = DENIED;
        } catch (IOException | RuntimeException e) {
            why[0] = IO;
        } catch (OutOfMemoryError e) {
            why[0] = NO_MEMORY;
        }
        return null;
    }

    private static final class TooBig extends RuntimeException { }

    /** The picture that was copied, as it is seen; null and the reason in why[0]: there is none. */
    public static Bitmap clipPicture(Context context, final int side, final long pixels, int[] why) {
        why[0] = NOT_FOUND;
        try {
            final ClipboardManager m = clipboard(context);
            final ClipData d = m != null ? m.getPrimaryClip() : null;
            Uri uri = null;
            if (d == null) return null;
            for (int i = 0; i < d.getItemCount() && uri == null; ++i) {
                final Uri at = d.getItemAt(i).getUri();
                final String type = at != null ? context.getContentResolver().getType(at) : null;
                if (type != null && ClipDescription.compareMimeTypes(type, "image/*")) uri = at;
                else if (at != null && context.getContentResolver().getStreamTypes(at, "image/*") != null) uri = at;
            }
            if (uri == null) return null;
            why[0] = IO;
            if (Build.VERSION.SDK_INT >= 28) {
                return ImageDecoder.decodeBitmap(ImageDecoder.createSource(context.getContentResolver(), uri), new ImageDecoder.OnHeaderDecodedListener() {
                    @Override public void onHeaderDecoded(ImageDecoder decoder, ImageDecoder.ImageInfo info, ImageDecoder.Source source) {
                        final int w = info.getSize().getWidth(), h = info.getSize().getHeight();
                        if (w > side || h > side || (long) w * h > pixels) throw new TooBig();
                        decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
                        decoder.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB));
                    }
                });
            }
            final BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            try (InputStream in = context.getContentResolver().openInputStream(uri)) { BitmapFactory.decodeStream(in, null, o); }
            if (o.outWidth <= 0 || o.outHeight <= 0) return null;
            if (o.outWidth > side || o.outHeight > side || (long) o.outWidth * o.outHeight > pixels) throw new TooBig();
            o.inJustDecodeBounds = false;
            o.inPreferredConfig = Bitmap.Config.ARGB_8888;
            try (InputStream in = context.getContentResolver().openInputStream(uri)) { return BitmapFactory.decodeStream(in, null, o); }
        } catch (TooBig e) {
            why[0] = TOO_BIG;
        } catch (SecurityException e) {
            why[0] = DENIED;
        } catch (IOException | RuntimeException e) {
            why[0] = IO;
        } catch (OutOfMemoryError e) {
            why[0] = NO_MEMORY;
        }
        return null;
    }

    /** The place of everything that was copied. Texts may be null; `types` and `data` are what only a provider can hand out, and `picture`
     * goes there as a PNG. */
    public static int clipPut(Context context, byte[] text, byte[] html, String[] types, byte[][] data, Bitmap picture) {
        final ArrayList<String> kinds = new ArrayList<>();
        final String page = html != null ? new String(html, StandardCharsets.UTF_8) : null;
        CharSequence plain = text != null ? new String(text, StandardCharsets.UTF_8) : null;
        Uri uri = null;
        boolean taken = false;
        try {
            final ClipboardManager m = clipboard(context);
            if (m == null) return UNSUPPORTED;
            if (plain == null && page != null) plain = Html.fromHtml(page, Html.FROM_HTML_MODE_COMPACT).toString();
            if (plain != null) kinds.add("text/plain");
            if (page != null) kinds.add("text/html");
            if (types.length != 0 || picture != null) {
                uri = LnvClipProvider.keep(context, types, data, picture, kinds);
                if (uri == null) return UNSUPPORTED;
            }
            m.setPrimaryClip(new ClipData("", kinds.toArray(new String[0]), new ClipData.Item(plain, page, null, uri)));
            taken = true;
            return OK;
        } catch (IOException e) {
            return IO;
        } catch (OutOfMemoryError e) {
            return NO_MEMORY;
        } catch (RuntimeException e) {                        /* a text of about a megabyte does not get through to the system */
            return TOO_BIG;
        } finally {
            if (taken) LnvClipProvider.only(context, uri);
            else LnvClipProvider.drop(context, uri);
        }
    }

    public static void clipClear(Context context) {
        final ClipboardManager m = clipboard(context);
        if (m == null) return;
        if (Build.VERSION.SDK_INT >= 28) m.clearPrimaryClip();
        else m.setPrimaryClip(ClipData.newPlainText("", ""));
        LnvClipProvider.only(context, null);
    }

    /* ---- Choosing files ------------------------------------------------------------------------------ */

    /** `endings` one in a line, null: any; `name` null: to open. The answer is TELL_CHOSEN. */
    public static void choose(final Activity activity, final String endings, final String name, final boolean many) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                final Intent intent = new Intent(name != null ? Intent.ACTION_CREATE_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT);
                final String[] types = types(endings);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                if (name != null) {
                    final String type = typeOf(name.substring(name.lastIndexOf('.') + 1));
                    /* The type of a name that the system does not know would get it a second ending. */
                    intent.setType(type != null ? type : "application/octet-stream").putExtra(Intent.EXTRA_TITLE, name);
                } else {
                    intent.setType(types.length == 1 ? types[0] : "*/*").putExtra(Intent.EXTRA_ALLOW_MULTIPLE, many);
                    if (types.length > 1) intent.putExtra(Intent.EXTRA_MIME_TYPES, types);
                }
                if (sActivity != activity) return;            /* the program is over */
                try {
                    if (sChooser == null) throw new ActivityNotFoundException();
                    sChooser.launch(intent);
                } catch (ActivityNotFoundException | SecurityException e) {
                    tell(TELL_CHOSEN, UNSUPPORTED, null);
                }
            }
        });
    }

    private static String typeOf(String ending) {
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(ending.toLowerCase(java.util.Locale.ROOT));
    }

    /** Files with an ending that has no type could not be chosen at all, so then all of them can. */
    private static String[] types(String endings) {
        final ArrayList<String> all = new ArrayList<>();
        if (endings == null) return new String[] {"*/*"};
        for (String e : endings.split("\n")) {
            final String type = e.isEmpty() ? null : typeOf(e);
            if (type == null) return new String[] {"*/*"};
            if (!all.contains(type)) all.add(type);
        }
        return all.toArray(new String[0]);
    }

    private static void chosen(ActivityResult result) {
        final Intent data = result.getResultCode() == Activity.RESULT_OK ? result.getData() : null;
        final ArrayList<String> all = new ArrayList<>();
        final ClipData many = data != null ? data.getClipData() : null;
        for (int i = 0; many != null && i < many.getItemCount(); ++i) {
            if (many.getItemAt(i).getUri() != null) all.add(many.getItemAt(i).getUri().toString());
        }
        if (all.isEmpty() && data != null && data.getData() != null) all.add(data.getData().toString());
        tell(TELL_CHOSEN, OK, list(all));
    }

    /* ---- Files ---------------------------------------------------------------------------------------- */

    private static int why(Throwable e) {
        if (e instanceof SecurityException) return DENIED;
        if (e instanceof FileNotFoundException) {
            final String m = e.getMessage();
            return m != null && (m.contains("EACCES") || m.contains("EPERM") || m.contains("EISDIR")) ? DENIED : NOT_FOUND;
        }
        return e instanceof UnsupportedOperationException ? UNSUPPORTED : IO;
    }

    /** A descriptor, or why not. May wait for whoever has the file, over the network too. */
    private static int openNow(Context context, String uri, String mode) {
        try (ParcelFileDescriptor f = context.getContentResolver().openFileDescriptor(Uri.parse(uri), mode)) {
            if (f == null) return IO;
            if (OsConstants.S_ISDIR(Os.fstat(f.getFileDescriptor()).st_mode)) return DENIED;
            return f.detachFd();
        } catch (IOException | ErrnoException | RuntimeException e) {
            return why(e);
        }
    }

    /** Whoever has the file sends it through a pipe: all of it here first, so that reading it waits for nobody. */
    private static int whole(Context context, int fd) {
        File temp = null;
        try (ParcelFileDescriptor from = ParcelFileDescriptor.adoptFd(fd)) {
            if (OsConstants.S_ISREG(Os.fstat(from.getFileDescriptor()).st_mode)) return from.detachFd();
            temp = File.createTempFile("lnv", null, context.getCacheDir());
            try (ParcelFileDescriptor to = ParcelFileDescriptor.open(temp, ParcelFileDescriptor.MODE_READ_WRITE)) {
                final byte[] buf = new byte[65536];
                final FileInputStream in = new FileInputStream(from.getFileDescriptor());
                final FileOutputStream out = new FileOutputStream(to.getFileDescriptor());
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
                Os.lseek(to.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                return to.detachFd();
            }
        } catch (IOException | ErrnoException | RuntimeException e) {
            return why(e);
        } finally {
            if (temp != null) temp.delete();                  /* it stays until it is closed */
        }
    }

    /* A thread that opens a file for one that may not wait. */
    private static final class Opening extends Thread {
        final Context context;
        final String uri, mode;
        long since = System.nanoTime();
        boolean there, done;                                  /* whoever has the file has answered; the file is open, or cannot be */
        boolean left;                                         /* the one who asked does not wait any more */
        int fd = BUSY;

        Opening(Context c, String u, String m) { super("lnv-open"); context = c; uri = u; mode = m; }

        @Override public void run() {
            /* Opening it to write empties it: not before it is known that somebody answers, and only for one who still waits. */
            name(context, uri);
            synchronized (this) {
                there = true;
                done = left && !mode.equals("r");
                notifyAll();
                if (done) return;
            }
            int got = openNow(context, uri, mode);
            if (got >= 0 && mode.equals("r")) got = whole(context, got);
            synchronized (this) { fd = got; done = true; since = System.nanoTime(); notifyAll(); }
        }

        synchronized boolean nothing() { return done && fd == BUSY; }

        synchronized int take(long ms) throws InterruptedException {
            final long until = System.nanoTime() + ms * 1000000L;
            /* A file that is being emptied is worth waiting for: the program may not ask again. */
            final long longer = until + 9 * 1000000000L;
            while (!done) {
                final long rest = (there && !mode.equals("r") ? longer : until) - System.nanoTime();
                if (rest <= 0) {
                    left = true;
                    return BUSY;
                }
                wait(rest / 1000000L + 1);
            }
            return fd;
        }
    }

    private static final Map<String, Opening> sOpenings = new HashMap<>();
    private static final int KEEP_SECONDS = 60;

    /** For a thread that draws: BUSY when it is not there within `ms`. It goes on, and whoever asks again gets it. */
    public static int openSoon(Context context, String uri, String mode, int ms) {
        final String key = mode + ' ' + uri;
        final Opening o;
        final int fd;
        synchronized (sOpenings) {
            Opening had = sOpenings.get(key);
            for (Iterator<Opening> i = sOpenings.values().iterator(); i.hasNext(); ) {      /* that nobody has asked for again */
                final Opening old = i.next();
                synchronized (old) {
                    if (old == had || !old.done || System.nanoTime() - old.since < KEEP_SECONDS * 1000000000L) continue;
                    if (old.fd >= 0) drop(old.fd);
                    i.remove();
                }
            }
            if (had == null || had.nothing()) {
                if (had == null && sOpenings.size() >= 8) return BUSY;
                had = new Opening(context, uri, mode);
                sOpenings.put(key, had);
                had.start();
            }
            o = had;
        }
        try {
            fd = o.take(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return BUSY;
        }
        if (fd != BUSY) synchronized (sOpenings) { sOpenings.remove(key); }
        return fd;
    }

    private static void drop(int fd) {
        try {
            ParcelFileDescriptor.adoptFd(fd).close();
        } catch (IOException ignored) {
        }
    }

    public static int open(Context context, String uri, String mode) {
        return openNow(context, uri, mode);
    }

    /** What the user calls the file; null: whoever has it does not say. */
    public static String name(Context context, String uri) {
        final Uri u = Uri.parse(uri);
        try (Cursor c = context.getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException ignored) {
        }
        return u.getLastPathSegment();
    }

    /** So that the file can be opened again after the program has ended. */
    public static int persist(Context context, String uri, boolean write) {
        final int flags = Intent.FLAG_GRANT_READ_URI_PERMISSION | (write ? Intent.FLAG_GRANT_WRITE_URI_PERMISSION : 0);
        try {
            context.getContentResolver().takePersistableUriPermission(Uri.parse(uri), flags);
            return OK;
        } catch (SecurityException e) {
            return ours(context, uri) ? OK : DENIED;                  /* what is in the program itself needs no permission to be kept */
        } catch (RuntimeException e) {
            return IO;
        }
    }

    private static boolean ours(Context context, String uri) {
        final String authority = Uri.parse(uri).getAuthority();
        final ProviderInfo p = authority != null ? context.getPackageManager().resolveContentProvider(authority, 0) : null;
        return p != null && p.packageName.equals(context.getPackageName());
    }
}
