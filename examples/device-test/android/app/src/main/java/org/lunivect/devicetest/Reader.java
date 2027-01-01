/*
 * The device test, from outside: what a service such as TalkBack finds in the window, and what comes of what it does there (T7-A11Y-01).
 * SPDX-License-Identifier: MIT
 *
 *     adb shell am instrument -w -r org.lunivect.devicetest/.Reader
 *     adb shell am start -n org.lunivect.devicetest/.DeviceTestActivity        as soon as it says "ready"
 *
 * It does not open the window by itself: some systems do not let a program do that which is not in front.
 * UiAutomation is such a service, and the system connects it for this alone: no setting is changed. Each answer is a line "check=good: ..." or
 * "check=bad: ...", and "heard=..." is one place where a reader stops, as it is told of it; tools/android/device_test.py reads them. How it
 * sounds, only somebody who listens can say.
 */
package org.lunivect.devicetest;

import android.app.Instrumentation;
import android.app.UiAutomation;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;

import org.lunivect.app.LnvAccessibility;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.Predicate;

public final class Reader extends Instrumentation {
    private static final String[] PAGES = {"设备", "画图", "触摸", "打字", "系统", "声音", "颜色", "读屏", "切换", "导出"};
    private static final long PATIENCE_MS = 4000;

    private UiAutomation service;
    private final List<AccessibilityEvent> heard = new ArrayList<>();

    @Override public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        start();
    }

    private void check(boolean good, String what) {
        final Bundle b = new Bundle();
        b.putString("check", (good ? "good: " : "bad: ") + what);
        sendStatus(0, b);
    }

    @Override public void onStart() {
        super.onStart();
        try {
            final ActivityMonitor window = addMonitor(DeviceTestActivity.class.getName(), null, false);
            final Bundle ready = new Bundle();
            ready.putString("ready", "yes");
            sendStatus(0, ready);
            if (waitForMonitorWithTimeout(window, 15000) == null || !until(() -> number("sBridge") != 0)) {
                check(false, "窗口没有打开，下面的都没有查");
                finish(0, new Bundle());
                return;
            }
            SystemClock.sleep(2500);
            check(number("sCopies") == 0, "窗口开着，没有服务：一次也没有抄过（" + number("sCopies") + "）");
            host = ((View) held("sView")).getAccessibilityClassName().toString();
            service = getUiAutomation();
            service.setOnAccessibilityEventListener(e -> {
                synchronized (heard) { heard.add(AccessibilityEvent.obtain(e)); }
            });
            check(until(() -> named("设备") != null), "有服务以后读得到窗口");
            for (String page : PAGES) page(page);
            tasks();
        } catch (Exception e) {
            check(false, "中途出错：" + e);
        }
        finish(0, new Bundle());
    }

    private static Object held(String field) {
        try {
            final Field f = LnvAccessibility.class.getDeclaredField(field);
            f.setAccessible(true);
            return f.get(null);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }
    private static long number(String field) { return ((Number) held(field)).longValue(); }

    /* ---- What there is --------------------------------------------------------------------------- */

    private boolean until(BooleanSupplier what) {
        final long end = SystemClock.uptimeMillis() + PATIENCE_MS;
        while (SystemClock.uptimeMillis() < end) {
            if (what.getAsBoolean()) return true;
            SystemClock.sleep(30);
        }
        return what.getAsBoolean();
    }

    private String host;                                       /* what the system calls the SurfaceView: it is not the same in all versions */

    /** Everything in the SurfaceView is from Lunivect. */
    private void walk(AccessibilityNodeInfo n, boolean in, List<AccessibilityNodeInfo> out) {
        if (n == null) return;
        if (in) out.add(n);
        in = in || host.contentEquals(n.getClassName());
        for (int i = 0; i < n.getChildCount(); i++) walk(n.getChild(i), in, out);
    }

    private List<AccessibilityNodeInfo> all() {
        final List<AccessibilityNodeInfo> out = new ArrayList<>();
        walk(service.getRootInActiveWindow(), false, out);
        return out;
    }

    private static String text(CharSequence s) { return s != null ? s.toString() : ""; }

    private static String name(AccessibilityNodeInfo n) {
        final String about = text(n.getContentDescription());
        if (!about.isEmpty()) return about;
        return "android.widget.EditText".contentEquals(n.getClassName()) ? text(n.getHintText()) : text(n.getText());
    }

    private AccessibilityNodeInfo first(Predicate<AccessibilityNodeInfo> is) {
        for (AccessibilityNodeInfo n : all()) if (is.test(n)) return n;
        return null;
    }
    private AccessibilityNodeInfo named(String name) { return first(n -> name.equals(name(n))); }
    private AccessibilityNodeInfo named(String name, String kind) { return first(n -> name.equals(name(n)) && kind.contentEquals(n.getClassName())); }

    private static boolean can(AccessibilityNodeInfo n, AccessibilityNodeInfo.AccessibilityAction what) { return n.getActionList().contains(what); }

    private boolean act(AccessibilityNodeInfo n, int action) { return n != null && n.performAction(action); }

    private boolean said(int type, String of) {
        synchronized (heard) {
            for (AccessibilityEvent e : heard) {
                if (e.getEventType() != type) continue;
                if (of == null || (!e.getText().isEmpty() && of.equals(text(e.getText().get(0))))) return true;
            }
        }
        return false;
    }
    private void quiet() {
        synchronized (heard) { heard.clear(); }
    }

    /* ---- Each page ------------------------------------------------------------------------------- */

    private void heard(String page, AccessibilityNodeInfo n, Rect box) {
        final StringBuilder s = new StringBuilder(page + "|" + n.getClassName().toString().replaceAll(".*\\.", "") + "|" + name(n) + "|");
        final CharSequence role = n.getExtras().getCharSequence("AccessibilityNodeInfo.roleDescription");
        final Bundle b = new Bundle();
        if (Build.VERSION.SDK_INT >= 30 && n.getStateDescription() != null) s.append(n.getStateDescription());
        s.append('|');
        if (role != null) s.append(role).append(' ');
        if (n.isHeading()) s.append("标题 ");
        if (n.isCheckable()) s.append(n.isChecked() ? "开着 " : "关着 ");
        if (n.isSelected()) s.append("已选中 ");
        if (n.isClickable()) s.append("能点 ");
        if (n.isEditable()) s.append("能写 ");
        if (n.isPassword()) s.append("密码 ");
        if (!n.isEnabled()) s.append("不能用 ");
        if (!n.isVisibleToUser()) s.append("看不见 ");
        b.putString("heard", s.append('|').append(box.toShortString()).toString().replace('\n', ' '));
        sendStatus(0, b);
    }

    private void page(String page) {
        final Rect screen = new Rect(), box = new Rect();
        final Set<String> places = new HashSet<>();
        int stops = 0, nameless = 0, outside = 0, twice = 0, deaf = 0;
        final StringBuilder which = new StringBuilder();
        check(act(named(page, "android.widget.Button"), AccessibilityNodeInfo.ACTION_CLICK), page + "：从系统那边点");
        check(until(() -> { final AccessibilityNodeInfo tab = named(page, "android.widget.Button"); return tab != null && tab.isSelected(); }), page + "：打开了，说自己已选中");
        SystemClock.sleep(400);
        service.getRootInActiveWindow().getBoundsInScreen(screen);
        for (AccessibilityNodeInfo n : all()) {
            final boolean stop = Build.VERSION.SDK_INT >= 28 ? n.isScreenReaderFocusable() : n.isImportantForAccessibility();
            if (!stop) continue;
            stops++;
            n.getBoundsInScreen(box);
            heard(page, n, box);
            if (name(n).trim().isEmpty()) { nameless++; which.append(" 没有名字：").append(n.getClassName()).append(box.toShortString()); }
            if (!can(n, AccessibilityNodeInfo.AccessibilityAction.ACTION_ACCESSIBILITY_FOCUS)) deaf++;
            if (!n.isVisibleToUser()) continue;
            if (box.isEmpty() || !screen.contains(box)) { outside++; which.append(" 不在屏幕里：").append(name(n)).append(box.toShortString()); }
            if (n.isClickable() && !places.add(box.toShortString())) { twice++; which.append(" 叠在一起：").append(name(n)); }
        }
        check(stops > PAGES.length && nameless + outside + twice + deaf == 0,
              page + "：停 " + stops + " 处，都有名字，外框都在屏幕里，能点的不重叠" + which);
    }

    /* ---- What somebody is asked to do on the page for it ----------------------------------------- */

    private AccessibilityNodeInfo row(int number) { return first(n -> ("第 " + number + " 首").equals(name(n))); }

    private void tasks() throws ReflectiveOperationException {
        act(named("读屏"), AccessibilityNodeInfo.ACTION_CLICK);
        check(until(() -> named("灯") != null), "到读屏那一页");
        lamp();
        slider();
        songs();
        some();
        field();
        dialog();
        finger();
    }

    private void lamp() {
        final AccessibilityNodeInfo lamp = named("灯", "android.widget.Switch");
        check(lamp != null && lamp.isCheckable() && !lamp.isChecked() && lamp.isClickable(), "灯是一个关着的开关");
        quiet();
        check(act(lamp, AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS) && until(() -> named("灯").isAccessibilityFocused()), "光标到灯上");
        check(until(() -> said(AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED, "灯")), "系统听到光标到了");
        check(act(lamp, AccessibilityNodeInfo.ACTION_CLICK) && until(() -> named("灯").isChecked()), "点一下，灯开了");
        check(until(() -> said(AccessibilityEvent.TYPE_VIEW_CLICKED, "灯")), "系统听到点了一下");
        check(named("灯").isAccessibilityFocused(), "光标还在灯上");
    }

    private float bright() {
        final AccessibilityNodeInfo n = named("亮度");
        return n != null && n.getRangeInfo() != null ? n.getRangeInfo().getCurrent() : -1.0f;
    }

    /** The third state of a check box: in words, and from Android 16 on also as a state. */
    private void some() throws ReflectiveOperationException {
        final AccessibilityNodeInfo n = named("全部歌曲", "android.widget.CheckBox");
        check(n != null && n.isCheckable() && !n.isChecked(), "全部歌曲是一个复选框");
        if (n == null) return;
        if (Build.VERSION.SDK_INT >= 30) check("部分选中".equals(text(n.getStateDescription())), "全部歌曲说的是部分选中");
        if (Build.VERSION.SDK_INT >= 36) check(Integer.valueOf(2).equals(AccessibilityNodeInfo.class.getMethod("getChecked").invoke(n)), "系统知道它是部分选中");
    }

    /** Two emoji that begin with the same half: what has changed are whole characters. */
    private void emoji(AccessibilityNodeInfo n) {
        final Bundle one = new Bundle(), two = new Bundle();
        one.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "a\uD83D\uDE00b");
        two.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "a\uD83D\uDE01b");
        n.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, one);
        until(() -> "a\uD83D\uDE00b".equals(text(named("名字").getText())));
        quiet();
        n.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, two);
        check(until(() -> {
            synchronized (heard) {
                for (AccessibilityEvent e : heard)
                    if (e.getEventType() == AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED && e.getFromIndex() == 1 && e.getRemovedCount() == 2 && e.getAddedCount() == 2) return true;
            }
            return false;
        }), "换一个表情，系统听到的是整个字");
    }

    private void slider() {
        final Bundle half = new Bundle();
        half.putFloat(AccessibilityNodeInfo.ACTION_ARGUMENT_PROGRESS_VALUE, 50.0f);
        final AccessibilityNodeInfo n = named("亮度", "android.widget.SeekBar");
        final float was = bright();
        check(n != null && n.getRangeInfo() != null && n.getRangeInfo().getMax() == 100.0f, "亮度是滑杆，从 0 到 100");
        check(act(n, AccessibilityNodeInfo.ACTION_SCROLL_FORWARD) && until(() -> bright() == was + 10.0f), "调大一格");
        check(n != null && n.performAction(android.R.id.accessibilityActionSetProgress, half) && until(() -> bright() == 50.0f), "直接设成一半");
        if (Build.VERSION.SDK_INT >= 30) check("50%".equals(text(named("亮度").getStateDescription())), "念的是 50%");
    }

    private void songs() {
        final AccessibilityNodeInfo[] list = {first(n -> "android.widget.ListView".contentEquals(n.getClassName()))};
        check(list[0] != null && "歌单".equals(name(list[0])) && list[0].getCollectionInfo() != null && list[0].getCollectionInfo().getRowCount() == 100,
              "歌单是一个有 100 行的列表");
        for (int k = 0; k < 40 && (row(30) == null || !row(30).isVisibleToUser()); k++) {
            quiet();
            if (!act(first(n -> "android.widget.ListView".contentEquals(n.getClassName())), AccessibilityNodeInfo.ACTION_SCROLL_FORWARD)) break;
            if (!until(() -> said(AccessibilityEvent.TYPE_VIEW_SCROLLED, null))) break;
        }
        final AccessibilityNodeInfo n = row(30);
        check(n != null && n.isVisibleToUser(), "一页一页翻到第 30 行");
        if (n == null) return;
        check(n.getCollectionItemInfo() != null && n.getCollectionItemInfo().getRowIndex() == 29, "它说自己是第 30 行");
        check(act(n, AccessibilityNodeInfo.ACTION_CLICK) && until(() -> row(30) != null && row(30).isSelected()), "点一下就选中");
    }

    private void field() {
        final Bundle words = new Bundle(), mark = new Bundle(), step = new Bundle();
        final AccessibilityNodeInfo n = named("名字", "android.widget.EditText");
        words.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "hello");
        mark.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, 1);
        mark.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, 3);
        step.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_MOVEMENT_GRANULARITY_INT, AccessibilityNodeInfo.MOVEMENT_GRANULARITY_CHARACTER);
        check(n != null && n.isEditable() && !n.isPassword() && n.isShowingHintText(), "名字是一个空的输入框");
        if (n == null) return;
        check(act(n, AccessibilityNodeInfo.ACTION_CLICK) && until(() -> named("名字").isFocused()), "点一下，开始打字");
        quiet();
        emoji(n);
        check(n.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, words) && until(() -> "hello".equals(text(named("名字").getText()))), "写进去");
        check(until(() -> said(AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED, "hello")), "系统听到写了什么");
        check(n.performAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, mark) && until(() -> {
            final AccessibilityNodeInfo now = named("名字");
            return now.getTextSelectionStart() == 1 && now.getTextSelectionEnd() == 3;
        }), "选中第二、三个字");
        quiet();
        check(n.performAction(AccessibilityNodeInfo.ACTION_NEXT_AT_MOVEMENT_GRANULARITY, step) && until(() -> named("名字").getTextSelectionStart() == 4), "一个字一个字地走");
        check(until(() -> said(AccessibilityEvent.TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY, "hello")), "系统听到走过了哪个字");
        act(named("名字"), AccessibilityNodeInfo.ACTION_CLEAR_FOCUS);
        check(until(() -> !named("名字").isFocused()), "打完了");
    }

    private void dialog() {
        final AccessibilityNodeInfo open = first(n -> "android.widget.Button".contentEquals(n.getClassName()) && name(n).startsWith("打开"));
        check(open != null, "有打开对话框的按钮");
        act(open, android.R.id.accessibilityActionShowOnScreen);
        quiet();
        check(act(open, AccessibilityNodeInfo.ACTION_CLICK) && until(() -> named("灯") == null && first(n -> "android.app.Dialog".contentEquals(n.getClassName())) != null),
              "对话框开着时只有它");
        check(until(() -> said(AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED, null)), "系统听到换了一屏");
        final AccessibilityNodeInfo close = first(n -> "android.widget.Button".contentEquals(n.getClassName()));
        check(act(close, AccessibilityNodeInfo.ACTION_CLICK) && until(() -> named("灯") != null), "关掉以后又回来");
        check(!act(close, AccessibilityNodeInfo.ACTION_CLICK), "关掉的按钮点不了");
    }

    /** As the system does it while touches are explored, which is a setting: so not through the system. */
    private void finger() throws ReflectiveOperationException {
        final Method explore = LnvAccessibility.class.getDeclaredMethod("explore", boolean.class, float.class, float.class);
        final AccessibilityNodeInfo lamp = named("灯");
        final Rect box = new Rect();
        explore.setAccessible(true);
        act(lamp, android.R.id.accessibilityActionShowOnScreen);
        SystemClock.sleep(600);
        named("灯").getBoundsInScreen(box);
        quiet();
        runOnMainSync(() -> touch(explore, true, box));
        runOnMainSync(() -> touch(explore, false, box));
        check(until(() -> said(AccessibilityEvent.TYPE_VIEW_HOVER_EXIT, "灯")) && said(AccessibilityEvent.TYPE_VIEW_HOVER_ENTER, "灯"), "手指摸到灯，念的是灯");
    }

    private static void touch(Method explore, boolean down, Rect box) {
        try {
            explore.invoke(null, down, box.exactCenterX(), box.exactCenterY());
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }
}
