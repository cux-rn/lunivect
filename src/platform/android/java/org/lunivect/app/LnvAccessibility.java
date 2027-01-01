/*
 * Lunivect App - what TalkBack, Switch Access, Voice Access and uiautomator find in the window, for src/app/a11y_android.c (RFC-0059 section 3).
 * SPDX-License-Identifier: MIT
 *
 * The system asks here on the main thread, and has its answer from the last copy of the window, which nobody writes to. What it wants to have
 * done goes to the thread of Lunivect, and nobody waits for that. All of this class is used on the main thread, but for what is called from
 * the native side, which only posts.
 */
package org.lunivect.app;

import android.app.Activity;
import android.content.Context;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction;
import android.view.accessibility.AccessibilityNodeProvider;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.text.BreakIterator;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public final class LnvAccessibility {
    private LnvAccessibility() {}

    /* The bridge that is gone is not found by its number, so these can be called at any time. */
    private static native void nativeOn(long bridge, boolean on);
    private static native void nativeAsk(long bridge, int number, int what, int from, int to, float value, byte[] text);
    private static native void nativeFinger(long bridge, float x, float y, int touch);
    private static native void nativeAgain(long bridge);

    /* ==== The copy: as in src/app/a11y_shot.h ================================================= */

    private static final int FORMAT = 1, HEAD = 24, NODE = 80;
    private static final int UP = 1, KIND = 2, FLAGS = 3, LEFT = 4, TOP = 5, RIGHT = 6, BOTTOM = 7, NAME = 8, VALUE = 9, HINT = 10, FROM = 11,
            TO = 12, PLACE = 13, PLACES = 14, LOW = 15, HIGH = 16, NOW = 17, SCROLL = 18, SCROLL_MOST = 19;
    private static final int WORD_UP = 0, WORD_DOWN = 1, WORD_LINK = 2, WORD_TAB = 3;

    private static final int IS_TEXT = 1, IS_EDIT = 9, IS_LIST = 11, IS_TABS = 14, IS_DIALOG = 15, IS_LINK = 16, IS_TAB = 17;
    private static final String[] KINDS = {
        "android.view.View", "android.widget.TextView", "android.widget.ImageView", "android.widget.Button", "android.widget.CheckBox",
        "android.widget.RadioButton", "android.widget.Switch", "android.widget.SeekBar", "android.widget.ProgressBar", "android.widget.EditText",
        "android.widget.Spinner", "android.widget.ListView", "android.widget.ScrollView", "android.widget.HorizontalScrollView",
        "android.widget.TabWidget", "android.app.Dialog", "android.view.View", "android.view.View",
    };

    private static final int SEEN = 0x1, STOP = 0x2, CAN_CLICK = 0x4, CHECKABLE = 0x8, CHECKED = 0x10, MIXED = 0x20, SELECTED = 0x40, DISABLED = 0x80,
            CAN_FOCUS = 0x100, FOCUSED = 0x200, CAN_WRITE = 0x400, PASSWORD = 0x800, LINES = 0x1000, HEADING = 0x2000, CAN_FORWARD = 0x4000,
            CAN_BACK = 0x8000, ACROSS = 0x10000, CAN_OPEN = 0x20000, CAN_SHUT = 0x40000, CAN_MORE = 0x80000, CAN_LESS = 0x100000, CAN_UP = 0x200000,
            CAN_DOWN = 0x400000, CAN_SHOW = 0x800000, CAN_SET = 0x1000000, HAS_RANGE = 0x2000000, INVALID = 0x4000000, TREE = 0x8000000,
            MULTI = 0x10000000;

    private static final int DO_CLICK = 1, DO_FOCUS = 2, DO_BLUR = 3, DO_ON = 4, DO_OFF = 5, DO_SCROLL = 6, DO_MORE = 7, DO_LESS = 8, DO_OPEN = 9,
            DO_SHUT = 10, DO_UP = 11, DO_DOWN = 12, DO_SHOW = 13, DO_WRITE = 14, DO_MARK = 15, DO_SET = 16;

    private static final int TELL_TREE = 0x2, TELL_SCREEN = 0x4, TELL_FOCUS = 0x8, TELL_NAME = 0x10, TELL_VALUE = 0x20, TELL_STATE = 0x40;

    /* Two actions that the system does not know. An own one has to look like a resource; these belong to no package. */
    private static final int ACTION_UP = 0x0FF00001, ACTION_DOWN = 0x0FF00002;

    private static final class Shot {
        final int count;
        private final ByteBuffer block;
        private final int[] next, first;                      /* of the children: index, -1 at the end; first[count]: of the window itself */
        private final int[] table;                            /* number -> 1 + index */

        Shot(byte[] bytes) {
            block = ByteBuffer.wrap(bytes).order(ByteOrder.nativeOrder());
            count = block.getInt(0) == FORMAT ? block.getInt(4) : 0;
            next = new int[count];
            first = new int[count + 1];
            table = new int[Math.max(Integer.highestOneBit(Math.max(count, 1)) * 4, 16)];
            java.util.Arrays.fill(first, -1);
            for (int i = count - 1; i >= 0; i--) {
                final int up = get(i, UP) >= 0 ? get(i, UP) : count;
                next[i] = first[up];
                first[up] = i;
                int at = slot(number(i));
                while (table[at] != 0) at = (at + 1) & (table.length - 1);
                table[at] = i + 1;
            }
        }

        private int slot(int number) { return (number * 0x9E3779B9 >>> 8) & (table.length - 1); }
        int get(int i, int field) { return block.getInt(HEAD + i * NODE + field * 4); }
        float real(int i, int field) { return block.getFloat(HEAD + i * NODE + field * 4); }
        int number(int i) { return get(i, 0); }
        boolean is(int i, int flag) { return (get(i, FLAGS) & flag) != 0; }

        /** -1: it is not there. */
        int find(int number) {
            for (int at = slot(number); table[at] != 0; at = (at + 1) & (table.length - 1)) if (number(table[at] - 1) == number) return table[at] - 1;
            return -1;
        }

        private String at(int where) {
            return where == 0 ? "" : new String(block.array(), where + 4, block.getInt(where), StandardCharsets.UTF_8);
        }
        String text(int i, int field) { return at(get(i, field)); }
        String word(int which) { return at(block.getInt(8 + which * 4)); }

        /** What is read of it, and what can be read letter by letter. */
        String spoken(int i) {
            if (get(i, KIND) == IS_EDIT) return text(i, VALUE);
            final String name = text(i, NAME), hint = text(i, HINT), value = text(i, VALUE);
            final StringBuilder all = new StringBuilder(name);
            if (Build.VERSION.SDK_INT < 30 || get(i, KIND) == IS_TEXT) more(all, value);          /* else it is the state */
            more(all, hint);
            return all.toString();
        }
        private static void more(StringBuilder all, String s) {
            if (s.isEmpty()) return;
            if (all.length() != 0) all.append(", ");
            all.append(s);
        }

        int focused() {
            for (int i = 0; i < count; i++) if (is(i, FOCUSED)) return i;
            return -1;
        }
    }

    /* ==== When ================================================================================ */

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static long sBridge;                              /* 0: there is no window */
    private static View sView;
    private static AccessibilityManager sManager;
    private static Shot sShot;                                /* null: nobody listens, or it is not there yet */
    private static int sCursor;                               /* the one that the service is on */
    private static int sWalked, sWalkedAt;                    /* letter by letter: in which one, and behind how many */
    private static int sCopies;                               /* for the device test: there is none as long as nobody listens */

    private static final AccessibilityManager.AccessibilityStateChangeListener STATE = new AccessibilityManager.AccessibilityStateChangeListener() {
        @Override public void onAccessibilityStateChanged(boolean on) {
            if (sBridge == 0) return;
            if (!on) forget();
            nativeOn(sBridge, on);
        }
    };

    private static void forget() {
        sShot = null;
        sCursor = sWalked = sHover = 0;
    }

    private static View surface(View v) {
        if (v instanceof SurfaceView || !(v instanceof ViewGroup)) return v instanceof SurfaceView ? v : null;
        final ViewGroup g = (ViewGroup) v;
        for (int i = 0; i < g.getChildCount(); i++) {
            final View found = surface(g.getChildAt(i));
            if (found != null) return found;
        }
        return null;
    }

    static void begin(final Activity activity, final long bridge) {
        MAIN.post(new Runnable() {
            @Override public void run() {
                final View v = surface(activity.getWindow().getDecorView());
                if (v == null) return;
                if (sBridge != 0) leave();
                sBridge = bridge;
                sView = v;
                sManager = (AccessibilityManager) activity.getSystemService(Context.ACCESSIBILITY_SERVICE);
                v.setAccessibilityDelegate(DELEGATE);
                v.setOnHoverListener(HOVER);
                sManager.addAccessibilityStateChangeListener(STATE);
                if (sManager.isEnabled()) nativeOn(bridge, true);
            }
        });
    }

    static void end(final long bridge) {
        MAIN.post(new Runnable() { @Override public void run() { if (sBridge == bridge) leave(); } });
    }

    private static void leave() {
        sManager.removeAccessibilityStateChangeListener(STATE);
        sView.setAccessibilityDelegate(null);
        sView.setOnHoverListener(null);
        forget();
        sBridge = 0;
        sView = null;
    }

    static void later(final long bridge, int ms) {
        MAIN.postDelayed(new Runnable() { @Override public void run() { nativeAgain(bridge); } }, ms);
    }

    /** `block` null: the last one is still right. */
    static void put(final long bridge, final byte[] block, final int what, final int to) {
        final Shot shot = block != null ? new Shot(block) : null;
        MAIN.post(new Runnable() {
            @Override public void run() {
                if (sBridge != bridge || !sManager.isEnabled()) return;
                final Shot old = sShot;
                if (shot != null) {
                    sShot = shot;
                    sCopies++;
                }
                if (sShot != null) tell(old, sShot, what, to);
            }
        });
    }

    static void say(final long bridge, final byte[] text, final boolean now) {
        MAIN.post(new Runnable() {
            @Override public void run() {
                if (sBridge != bridge || !sManager.isEnabled()) return;
                if (now) sManager.interrupt();
                final AccessibilityEvent e = event(AccessibilityEvent.TYPE_ANNOUNCEMENT, 0);
                e.getText().add(new String(text, StandardCharsets.UTF_8));
                send(e);
            }
        });
    }

    /* ==== What the system is told ============================================================= */

    /** `number` 0: the window. */
    private static AccessibilityEvent event(int type, int number) {
        final AccessibilityEvent e = AccessibilityEvent.obtain(type);
        final int i = number != 0 && sShot != null ? sShot.find(number) : -1;
        e.setPackageName(sView.getContext().getPackageName());
        if (i < 0) {
            e.setSource(sView);
            e.setClassName(sView.getAccessibilityClassName());
            return e;
        }
        e.setSource(sView, number);
        e.setClassName(KINDS[sShot.get(i, KIND)]);
        e.setEnabled(!sShot.is(i, DISABLED));
        e.setChecked(sShot.is(i, CHECKED));
        e.setPassword(sShot.is(i, PASSWORD));
        return e;
    }

    private static void send(AccessibilityEvent e) {
        final ViewParent parent = sView.getParent();
        if (parent != null) parent.requestSendAccessibilityEvent(sView, e);
    }

    private static void send(int type, int number) {
        final AccessibilityEvent e = event(type, number);
        final int i = number != 0 && sShot != null ? sShot.find(number) : -1;
        if (i >= 0) e.getText().add(sShot.spoken(i));
        send(e);
    }

    private static void changed(int number, int types) {
        final AccessibilityEvent e = event(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED, number);
        e.setContentChangeTypes(types);
        send(e);
    }

    private static void tell(Shot old, Shot now, int what, int to) {
        if (old != null && old != now) {
            written(old, now);
            scrolled(old, now);
        }
        if ((what & TELL_TREE) != 0) changed(0, AccessibilityEvent.CONTENT_CHANGE_TYPE_SUBTREE);
        if ((what & TELL_SCREEN) != 0) {
            final boolean box = now.count != 0 && now.get(0, KIND) == IS_DIALOG;
            final AccessibilityEvent e = event(AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED, box ? now.number(0) : 0);
            if (box) {
                if (Build.VERSION.SDK_INT >= 28) e.setContentChangeTypes(AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_APPEARED);
                e.getText().add(now.text(0, NAME));
            }
            send(e);
        }
        if (now.find(to) < 0) return;
        if ((what & (TELL_NAME | TELL_VALUE | TELL_STATE)) != 0) {
            int types = 0;
            if ((what & TELL_NAME) != 0) types |= AccessibilityEvent.CONTENT_CHANGE_TYPE_TEXT | AccessibilityEvent.CONTENT_CHANGE_TYPE_CONTENT_DESCRIPTION;
            if ((what & (TELL_VALUE | TELL_STATE)) != 0)
                types |= Build.VERSION.SDK_INT >= 30 ? AccessibilityEvent.CONTENT_CHANGE_TYPE_STATE_DESCRIPTION : AccessibilityEvent.CONTENT_CHANGE_TYPE_CONTENT_DESCRIPTION;
            changed(to, types);
        }
        if ((what & TELL_FOCUS) != 0) send(AccessibilityEvent.TYPE_VIEW_FOCUSED, to);
    }

    /** Somebody has written in the field: the letters are read as they come. */
    private static void written(Shot old, Shot now) {
        final int i = now.focused(), was = i >= 0 && now.get(i, KIND) == IS_EDIT ? old.find(now.number(i)) : -1;
        if (was < 0) return;
        final String a = old.text(was, VALUE), b = now.text(i, VALUE);
        if (!a.equals(b)) {
            final int most = Math.min(a.length(), b.length());
            int head = 0, tail = 0;
            while (head < most && a.charAt(head) == b.charAt(head)) head++;
            if (head > 0 && Character.isHighSurrogate(a.charAt(head - 1))) head--;         // not from the middle of an emoji
            while (tail < most - head && a.charAt(a.length() - 1 - tail) == b.charAt(b.length() - 1 - tail)) tail++;
            if (tail > 0 && Character.isLowSurrogate(a.charAt(a.length() - tail))) tail--;
            final AccessibilityEvent e = event(AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED, now.number(i));
            e.setFromIndex(head);
            e.setRemovedCount(a.length() - tail - head);
            e.setAddedCount(b.length() - tail - head);
            e.setBeforeText(a);
            e.getText().add(b);
            send(e);
        }
        if (now.get(i, FROM) >= 0 && (now.get(i, FROM) != old.get(was, FROM) || now.get(i, TO) != old.get(was, TO))) {
            final AccessibilityEvent e = event(AccessibilityEvent.TYPE_VIEW_TEXT_SELECTION_CHANGED, now.number(i));
            e.setFromIndex(Math.min(now.get(i, FROM), b.length()));
            e.setToIndex(Math.min(now.get(i, TO), b.length()));
            e.setItemCount(b.length());
            e.getText().add(b);
            send(e);
        }
    }

    /** The service waits for this before it looks for the next row. */
    private static void scrolled(Shot old, Shot now) {
        for (int i = 0; i < now.count; i++) {
            if (now.get(i, SCROLL_MOST) == 0) continue;
            final int was = old.find(now.number(i)), by = was >= 0 ? now.get(i, SCROLL) - old.get(was, SCROLL) : 0;
            if (by == 0) continue;
            final AccessibilityEvent e = event(AccessibilityEvent.TYPE_VIEW_SCROLLED, now.number(i));
            final boolean across = now.is(i, ACROSS);
            e.setScrollable(true);
            e.setScrollX(across ? now.get(i, SCROLL) : 0);
            e.setScrollY(across ? 0 : now.get(i, SCROLL));
            e.setMaxScrollX(across ? now.get(i, SCROLL_MOST) : 0);
            e.setMaxScrollY(across ? 0 : now.get(i, SCROLL_MOST));
            if (Build.VERSION.SDK_INT >= 28) {
                e.setScrollDeltaX(across ? by : 0);
                e.setScrollDeltaY(across ? 0 : by);
            }
            if (now.get(i, PLACES) != 0) {
                int low = Integer.MAX_VALUE, high = 0;
                for (int k = now.first[i]; k >= 0; k = now.next[k]) {
                    if (now.get(k, PLACE) == 0 || !now.is(k, SEEN)) continue;
                    low = Math.min(low, now.get(k, PLACE));
                    high = Math.max(high, now.get(k, PLACE));
                }
                e.setItemCount(now.get(i, PLACES));
                if (high != 0) {
                    e.setFromIndex(low - 1);
                    e.setToIndex(high - 1);
                }
            }
            send(e);
        }
    }

    /* ==== A finger that explores ============================================================== */

    private static int sHover;                                /* what it is on */
    private static int sTouch, sAnswered;                     /* how often somebody has asked what is there, and heard */
    private static boolean sFinger;

    private static final View.OnHoverListener HOVER = new View.OnHoverListener() {
        @Override public boolean onHover(View v, MotionEvent e) {
            if (sBridge == 0 || !sManager.isTouchExplorationEnabled() || e.isFromSource(InputDevice.SOURCE_MOUSE)) return false;      /* a mouse is for the program */
            explore(e.getActionMasked() != MotionEvent.ACTION_HOVER_EXIT, e.getX(), e.getY());
            return true;
        }
    };

    private static void explore(boolean down, float x, float y) {
        sFinger = down;
        if (down) nativeFinger(sBridge, x, y, ++sTouch);
        else if (sTouch == sAnswered) over(0);                /* else a short touch: it is said what was there, and then that it is gone */
    }

    static void under(final long bridge, final int number, final int touch) {
        MAIN.post(new Runnable() {
            @Override public void run() {
                if (sBridge != bridge || !sManager.isEnabled()) return;
                sAnswered = touch;
                over(number);
                if (!sFinger && sTouch == touch) over(0);
            }
        });
    }

    private static void over(int number) {
        final int was = sHover;
        if (number == was) return;
        sHover = number;
        if (number != 0) send(AccessibilityEvent.TYPE_VIEW_HOVER_ENTER, number);
        if (was != 0) send(AccessibilityEvent.TYPE_VIEW_HOVER_EXIT, was);
    }

    /* ==== What it asks ======================================================================== */

    private static final View.AccessibilityDelegate DELEGATE = new View.AccessibilityDelegate() {
        @Override public AccessibilityNodeProvider getAccessibilityNodeProvider(View host) { return sShot != null ? PROVIDER : null; }
    };

    private static final AccessibilityNodeProvider PROVIDER = new AccessibilityNodeProvider() {
        @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int number) {
            if (sShot == null) return null;
            if (number == HOST_VIEW_ID) return window();
            final int i = sShot.find(number);
            return i >= 0 ? node(sShot, i) : null;
        }

        @Override public boolean performAction(int number, int action, Bundle with) {
            if (sShot == null) return false;
            if (number == HOST_VIEW_ID) return sView.performAccessibilityAction(action, with);
            final int i = sShot.find(number);
            return i >= 0 && act(sShot, i, action, with != null ? with : Bundle.EMPTY);
        }

        @Override public AccessibilityNodeInfo findFocus(int which) {
            if (sShot == null) return null;
            final int i = which == AccessibilityNodeInfo.FOCUS_ACCESSIBILITY ? sShot.find(sCursor) : sShot.focused();
            return i >= 0 ? node(sShot, i) : null;
        }

        @Override public List<AccessibilityNodeInfo> findAccessibilityNodeInfosByText(String text, int number) {
            final List<AccessibilityNodeInfo> found = new ArrayList<>();
            if (sShot == null || text == null || text.isEmpty()) return found;
            final String want = text.toLowerCase(Locale.ROOT);
            final int in = number == HOST_VIEW_ID ? -1 : sShot.find(number);
            for (int i = 0; i < sShot.count; i++) {
                int up = i;
                while (up >= 0 && up != in) up = sShot.get(up, UP);
                if (up == in && (sShot.text(i, NAME) + "\n" + sShot.text(i, VALUE)).toLowerCase(Locale.ROOT).contains(want)) found.add(node(sShot, i));
            }
            return found;
        }
    };

    private static AccessibilityNodeInfo window() {
        final AccessibilityNodeInfo n = AccessibilityNodeInfo.obtain(sView);
        sView.onInitializeAccessibilityNodeInfo(n);
        n.setFocusable(false);                                /* it has the keys for all that is in it. Nobody has to stop at the window */
        n.setFocused(false);
        n.setClickable(false);
        n.setLongClickable(false);
        for (int i = sShot.first[sShot.count]; i >= 0; i = sShot.next[i]) n.addChild(sView, sShot.number(i));
        return n;
    }

    /** setChecked(CHECKED_STATE_PARTIAL): newer than the SDK that this is compiled with. Older systems have the words for it. */
    private static void partly(AccessibilityNodeInfo n) {
        try {
            AccessibilityNodeInfo.class.getMethod("setChecked", int.class).invoke(n, 2);
        } catch (ReflectiveOperationException e) {
            // the words are there as well
        }
    }

    private static AccessibilityNodeInfo node(Shot s, int i) {
        final int number = s.number(i), kind = s.get(i, KIND), up = s.get(i, UP);
        final AccessibilityNodeInfo n = AccessibilityNodeInfo.obtain(sView, number);
        final String name = s.text(i, NAME), value = s.text(i, VALUE), spoken = s.spoken(i);
        final int[] at = new int[2];
        n.setPackageName(sView.getContext().getPackageName());
        n.setClassName(KINDS[kind]);
        if (up >= 0) n.setParent(sView, s.number(up));
        else n.setParent(sView);
        for (int k = s.first[i]; k >= 0; k = s.next[k]) n.addChild(sView, s.number(k));
        final Rect box = new Rect(s.get(i, LEFT), s.get(i, TOP), s.get(i, RIGHT), s.get(i, BOTTOM));
        sView.getLocationOnScreen(at);
        box.offset(at[0], at[1]);
        n.setBoundsInScreen(box);
        n.setVisibleToUser(s.is(i, SEEN) && sView.isShown());

        if (kind == IS_EDIT) {
            edit(n, s, i, name, value);
        } else if (kind == IS_TEXT) {
            n.setText(spoken);
        } else if (!spoken.isEmpty()) {
            n.setContentDescription(spoken);
        }
        if (Build.VERSION.SDK_INT >= 30 && kind != IS_EDIT && kind != IS_TEXT && !value.isEmpty()) n.setStateDescription(value);
        if (Build.VERSION.SDK_INT >= 28 && kind == IS_DIALOG) n.setPaneTitle(name.isEmpty() ? " " : name);
        if (kind == IS_LINK || kind == IS_TAB) n.getExtras().putCharSequence("AccessibilityNodeInfo.roleDescription", s.word(kind == IS_LINK ? WORD_LINK : WORD_TAB));
        n.setImportantForAccessibility(s.is(i, STOP) || kind == IS_DIALOG || kind == IS_LIST || kind == IS_TABS);
        if (Build.VERSION.SDK_INT >= 28) {
            n.setHeading(s.is(i, HEADING));
            n.setScreenReaderFocusable(s.is(i, STOP));
        }
        n.setEnabled(!s.is(i, DISABLED));
        n.setCheckable(s.is(i, CHECKABLE));
        n.setChecked(s.is(i, CHECKED));
        if (Build.VERSION.SDK_INT >= 36 && s.is(i, MIXED)) partly(n);
        n.setSelected(s.is(i, SELECTED));
        n.setClickable(s.is(i, CAN_CLICK));
        n.setFocusable(s.is(i, CAN_FOCUS));
        n.setFocused(s.is(i, FOCUSED));
        n.setAccessibilityFocused(number == sCursor);
        n.setScrollable(s.is(i, CAN_FORWARD | CAN_BACK));
        n.setContentInvalid(s.is(i, INVALID));
        if (s.is(i, HAS_RANGE)) {
            n.setRangeInfo(AccessibilityNodeInfo.RangeInfo.obtain(AccessibilityNodeInfo.RangeInfo.RANGE_TYPE_FLOAT, s.real(i, LOW), s.real(i, HIGH), s.real(i, NOW)));
        }
        if (s.get(i, PLACES) != 0) places(n, s, i, kind, up);
        actions(n, s, i, number);
        return n;
    }

    private static void edit(AccessibilityNodeInfo n, Shot s, int i, String name, String value) {
        final String hint = s.text(i, HINT);
        final StringBuilder about = new StringBuilder(name);
        Shot.more(about, hint);
        n.setEditable(s.is(i, CAN_WRITE));
        n.setPassword(s.is(i, PASSWORD));
        n.setMultiLine(s.is(i, LINES));
        n.setInputType(InputType.TYPE_CLASS_TEXT | (s.is(i, PASSWORD) ? InputType.TYPE_TEXT_VARIATION_PASSWORD : 0)
                | (s.is(i, LINES) ? InputType.TYPE_TEXT_FLAG_MULTI_LINE : 0));
        n.setHintText(about);
        n.setShowingHintText(value.isEmpty());                /* an empty field is read by what it is for */
        n.setText(value.isEmpty() ? about : value);
        if (s.get(i, FROM) >= 0) n.setTextSelection(Math.min(s.get(i, FROM), value.length()), Math.min(s.get(i, TO), value.length()));
    }

    private static void places(AccessibilityNodeInfo n, Shot s, int i, int kind, int up) {
        final int place = s.get(i, PLACE), places = s.get(i, PLACES), around = up >= 0 ? s.get(up, KIND) : -1;
        if (place == 0) {                                     /* the list itself */
            final int mode = s.is(i, MULTI) ? AccessibilityNodeInfo.CollectionInfo.SELECTION_MODE_MULTIPLE : AccessibilityNodeInfo.CollectionInfo.SELECTION_MODE_SINGLE;
            n.setCollectionInfo(AccessibilityNodeInfo.CollectionInfo.obtain(kind == IS_TABS ? 1 : places, kind == IS_TABS ? places : 1, s.is(i, TREE), mode));
        } else if (up >= 0) {
            final boolean across = around == IS_TABS;
            n.setCollectionItemInfo(AccessibilityNodeInfo.CollectionItemInfo.obtain(across ? 0 : place - 1, 1, across ? place - 1 : 0, 1, s.is(i, HEADING),
                    s.is(i, SELECTED)));
        }
    }

    private static void actions(AccessibilityNodeInfo n, Shot s, int i, int number) {
        final boolean slides = s.is(i, CAN_MORE | CAN_LESS), across = s.is(i, ACROSS);
        n.addAction(number == sCursor ? AccessibilityAction.ACTION_CLEAR_ACCESSIBILITY_FOCUS : AccessibilityAction.ACTION_ACCESSIBILITY_FOCUS);
        if (s.is(i, CAN_CLICK)) n.addAction(AccessibilityAction.ACTION_CLICK);
        if (s.is(i, CAN_FOCUS)) n.addAction(s.is(i, FOCUSED) ? AccessibilityAction.ACTION_CLEAR_FOCUS : AccessibilityAction.ACTION_FOCUS);
        if (s.is(i, CAN_FORWARD)) n.addAction(across ? AccessibilityAction.ACTION_SCROLL_RIGHT : AccessibilityAction.ACTION_SCROLL_DOWN);
        if (s.is(i, CAN_BACK)) n.addAction(across ? AccessibilityAction.ACTION_SCROLL_LEFT : AccessibilityAction.ACTION_SCROLL_UP);
        if (s.is(i, CAN_FORWARD) || (slides && s.real(i, NOW) < s.real(i, HIGH))) n.addAction(AccessibilityAction.ACTION_SCROLL_FORWARD);
        if (s.is(i, CAN_BACK) || (slides && s.real(i, NOW) > s.real(i, LOW))) n.addAction(AccessibilityAction.ACTION_SCROLL_BACKWARD);
        if (s.is(i, CAN_SET)) n.addAction(AccessibilityAction.ACTION_SET_PROGRESS);
        if (s.is(i, CAN_OPEN)) n.addAction(AccessibilityAction.ACTION_EXPAND);
        if (s.is(i, CAN_SHUT)) n.addAction(AccessibilityAction.ACTION_COLLAPSE);
        if (s.is(i, CAN_SHOW)) n.addAction(AccessibilityAction.ACTION_SHOW_ON_SCREEN);
        if (s.is(i, CAN_WRITE)) n.addAction(AccessibilityAction.ACTION_SET_TEXT);
        if (s.get(i, FROM) >= 0) n.addAction(AccessibilityAction.ACTION_SET_SELECTION);
        if (s.is(i, CAN_UP)) n.addAction(new AccessibilityAction(ACTION_UP, s.word(WORD_UP)));
        if (s.is(i, CAN_DOWN)) n.addAction(new AccessibilityAction(ACTION_DOWN, s.word(WORD_DOWN)));
        if (s.is(i, STOP) && !s.spoken(i).isEmpty()) {
            n.setMovementGranularities(AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER | AccessibilityNodeInfo.MOVEMENT_GRANULARITY_WORD
                    | AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PARAGRAPH);
            n.addAction(AccessibilityAction.ACTION_NEXT_AT_MOVEMENT_GRANULARITY);
            n.addAction(AccessibilityAction.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY);
        }
    }

    /* ==== What it wants ======================================================================= */

    private static boolean ask(int number, int what, int from, int to) {
        nativeAsk(sBridge, number, what, from, to, 0.0f, null);
        return true;
    }

    /** True: it is on its way. The copy says whether the thing can do that. */
    private static boolean act(Shot s, int i, int action, Bundle with) {
        final int number = s.number(i);
        switch (action) {
        case AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS:
            if (sCursor == number) return false;
            sCursor = number;
            sWalked = 0;
            sView.invalidate();                               /* the system draws the frame around it */
            send(AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED, number);
            return ask(number, DO_ON, 0, 0);
        case AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS:
            if (sCursor != number) return false;
            sCursor = 0;
            sView.invalidate();
            send(AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED, number);
            return ask(number, DO_OFF, 0, 0);
        case AccessibilityNodeInfo.ACTION_CLICK:
            if (!s.is(i, CAN_CLICK)) return false;
            ask(number, DO_CLICK, 0, 0);
            send(AccessibilityEvent.TYPE_VIEW_CLICKED, number);
            return true;
        case AccessibilityNodeInfo.ACTION_FOCUS: return s.is(i, CAN_FOCUS) && ask(number, DO_FOCUS, 0, 0);
        case AccessibilityNodeInfo.ACTION_CLEAR_FOCUS: return s.is(i, FOCUSED) && ask(number, DO_BLUR, 0, 0);
        case AccessibilityNodeInfo.ACTION_EXPAND: return s.is(i, CAN_OPEN) && ask(number, DO_OPEN, 0, 0);
        case AccessibilityNodeInfo.ACTION_COLLAPSE: return s.is(i, CAN_SHUT) && ask(number, DO_SHUT, 0, 0);
        case AccessibilityNodeInfo.ACTION_SCROLL_FORWARD:
            if (s.is(i, CAN_MORE)) return ask(number, DO_MORE, 0, 0);
            return s.is(i, CAN_FORWARD) && ask(number, DO_SCROLL, s.is(i, ACROSS) ? 1 : 0, s.is(i, ACROSS) ? 0 : 1);
        case AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD:
            if (s.is(i, CAN_LESS)) return ask(number, DO_LESS, 0, 0);
            return s.is(i, CAN_BACK) && ask(number, DO_SCROLL, s.is(i, ACROSS) ? -1 : 0, s.is(i, ACROSS) ? 0 : -1);
        case AccessibilityNodeInfo.ACTION_SET_TEXT: {
            final CharSequence text = with.getCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE);
            if (!s.is(i, CAN_WRITE)) return false;
            nativeAsk(sBridge, number, DO_WRITE, 0, 0, 0.0f, (text != null ? text.toString() : "").getBytes(StandardCharsets.UTF_8));
            return true;
        }
        case AccessibilityNodeInfo.ACTION_SET_SELECTION: {
            final int end = s.text(i, VALUE).length();        /* without a place: nothing is selected any more */
            final int from = with.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, end);
            final int to = with.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, end);
            return s.get(i, FROM) >= 0 && from >= 0 && to >= 0 && from <= end && to <= end && ask(number, DO_MARK, from, to);
        }
        case AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY: return walk(s, i, with, action, true);
        case AccessibilityNodeInfo.ACTION_PREVIOUS_AT_MOVEMENT_GRANULARITY: return walk(s, i, with, action, false);
        case ACTION_UP: return s.is(i, CAN_UP) && ask(number, DO_UP, 0, 0);
        case ACTION_DOWN: return s.is(i, CAN_DOWN) && ask(number, DO_DOWN, 0, 0);
        default: break;
        }
        if (action == android.R.id.accessibilityActionShowOnScreen) return s.is(i, CAN_SHOW) && ask(number, DO_SHOW, 0, 0);
        if (action == android.R.id.accessibilityActionScrollDown) return s.is(i, CAN_FORWARD) && ask(number, DO_SCROLL, 0, 1);
        if (action == android.R.id.accessibilityActionScrollUp) return s.is(i, CAN_BACK) && ask(number, DO_SCROLL, 0, -1);
        if (action == android.R.id.accessibilityActionScrollRight) return s.is(i, CAN_FORWARD) && ask(number, DO_SCROLL, 1, 0);
        if (action == android.R.id.accessibilityActionScrollLeft) return s.is(i, CAN_BACK) && ask(number, DO_SCROLL, -1, 0);
        if (action == android.R.id.accessibilityActionSetProgress) {
            final float value = with.getFloat(AccessibilityNodeInfo.ACTION_ARGUMENT_PROGRESS_VALUE, Float.NaN);
            if (!s.is(i, CAN_SET) || Float.isNaN(value)) return false;
            nativeAsk(sBridge, number, DO_SET, 0, 0, Math.min(Math.max(value, s.real(i, LOW)), s.real(i, HIGH)), null);
            return true;
        }
        return false;
    }

    /** One letter, word or paragraph further. In a field the caret goes along. */
    private static boolean walk(Shot s, int i, Bundle with, int action, boolean ahead) {
        final int by = with.getInt(AccessibilityNodeInfo.ACTION_ARGUMENT_MOVEMENT_GRANULARITY_INT), number = s.number(i);
        final boolean field = s.get(i, KIND) == IS_EDIT && s.get(i, TO) >= 0;
        final String text = s.spoken(i);
        if (sWalked != number) {
            sWalked = number;
            sWalkedAt = field ? Math.min(s.get(i, TO), text.length()) : ahead ? 0 : text.length();
        }
        final int[] part = part(text, Math.min(sWalkedAt, text.length()), by, ahead);
        if (part == null) return false;
        sWalkedAt = ahead ? part[1] : part[0];
        if (field) {
            final boolean more = with.getBoolean(AccessibilityNodeInfo.ACTION_ARGUMENT_EXTEND_SELECTION_BOOLEAN);
            ask(number, DO_MARK, more ? s.get(i, FROM) : sWalkedAt, sWalkedAt);
        }
        final AccessibilityEvent e = event(AccessibilityEvent.TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY, number);
        e.setFromIndex(part[0]);
        e.setToIndex(part[1]);
        e.setAction(action);
        e.setMovementGranularity(by);
        e.getText().add(text);
        send(e);
        return true;
    }

    /** The next one behind `at`, or the one before it: from, to. null: there is none. */
    private static int[] part(String text, int at, int by, boolean ahead) {
        final BreakIterator it;
        if (by == AccessibilityNodeInfo.MOVEMENT_GRANULARITY_PARAGRAPH) {
            int from = at, to = at;
            if (ahead) {
                while (from < text.length() && text.charAt(from) == '\n') from++;
                to = text.indexOf('\n', from);
                if (to < 0) to = text.length();
            } else {
                while (to > 0 && text.charAt(to - 1) == '\n') to--;
                from = text.lastIndexOf('\n', to - 1) + 1;
            }
            return from < to ? new int[] {from, to} : null;
        }
        if (by == AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER) it = BreakIterator.getCharacterInstance();
        else if (by == AccessibilityNodeInfo.MOVEMENT_GRANULARITY_WORD) it = BreakIterator.getWordInstance();
        else return null;
        it.setText(text);
        while (ahead ? at < text.length() : at > 0) {
            final int other = ahead ? it.following(at) : it.preceding(at);
            if (other == BreakIterator.DONE) return null;
            final int from = Math.min(at, other), to = Math.max(at, other);
            if (by == AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER || Character.isLetterOrDigit(text.codePointAt(from))) return new int[] {from, to};
            at = other;                                       /* spaces and commas are not words */
        }
        return null;
    }
}
