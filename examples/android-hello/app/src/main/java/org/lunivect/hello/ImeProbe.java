package org.lunivect.hello;

import android.text.Editable;
import android.text.Selection;
import android.util.Log;
import android.view.KeyEvent;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.InputConnection;
import java.nio.charset.StandardCharsets;
import java.util.Random;
import java.util.concurrent.CountDownLatch;

/**
 * Types as a soft keyboard does, through the InputConnection that a real one gets, and compares the control's text and selection with what
 * the keyboard has. Started by tools/android/ime_probe.py, which reads what it logs; the ordinary example does not run it.
 */
final class ImeProbe extends Thread {
    static native void enable();
    static native boolean focus(int which);
    static native boolean set(int which, byte[] utf8);
    static native byte[] get(int which, int[] selection);
    static native void openPlain();
    static native byte[] heard(boolean composed);

    private static final int FIELD = 0, AREA = 1, PASSWORD = 2, TEN = 3;      /* as in ime_probe.c */
    private static final String T = "IMEPROBE";

    private interface Step {
        void run(InputConnection c);
    }

    private final HelloActivity activity;
    private final boolean ui;
    private int bad = 0, good = 0;

    ImeProbe(HelloActivity activity, boolean ui) {
        this.activity = activity;
        this.ui = ui;
    }

    private static void nap(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /** In order, on the main thread, as the calls of a real keyboard arrive; does not wait. Lost while no keyboard is open, as there. */
    private void go(Step s) {
        activity.runOnUiThread(() -> {
            final InputConnection c = activity.connection();
            if (c != null) s.run(c);
        });
    }

    private void onMain(Runnable r) {
        final CountDownLatch done = new CountDownLatch(1);
        activity.runOnUiThread(() -> {
            r.run();
            done.countDown();
        });
        try {
            done.await();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    private void sync() {
        onMain(() -> { });
    }

    private void compose(final String s) { go(c -> c.setComposingText(s, 1)); }
    private void commit(final String s) { go(c -> c.commitText(s, 1)); }
    private void finish() { go(c -> c.finishComposingText()); }
    private void region(final int from, final int to) { go(c -> c.setComposingRegion(from, to)); }
    private void select(final int from, final int to) { go(c -> c.setSelection(from, to)); }
    private void del(final int before, final int after) { go(c -> c.deleteSurroundingText(before, after)); }
    private void delCp(final int before, final int after) { go(c -> c.deleteSurroundingTextInCodePoints(before, after)); }
    private void key(final int code) {
        go(c -> { c.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, code)); c.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, code)); });
    }

    /** Its text and its selection. */
    private String[] keyboard() {
        final String[] r = {"(closed)", ""};
        onMain(() -> {
            final InputConnection c = activity.connection();
            if (c == null) return;
            final Editable e = ((BaseInputConnection) c).getEditable();
            final int from = Selection.getSelectionStart(e), to = Selection.getSelectionEnd(e);
            /* Half of a pair, which a keyboard can leave when it deletes by units, is U+FFFD in the control. */
            r[0] = new String(e.toString().getBytes(StandardCharsets.UTF_16LE), StandardCharsets.UTF_16LE);
            r[1] = Math.min(from, to) + "," + Math.max(from, to);
        });
        return r;
    }

    private static int units(byte[] b, int at) {
        return new String(b, 0, Math.min(at, b.length), StandardCharsets.UTF_8).length();
    }

    private static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }

    private String text(int which) {
        final byte[] b = get(which, new int[2]);
        return b == null ? "(not readable)" : new String(b, StandardCharsets.UTF_8);
    }

    private void result(boolean ok, String name, String more) {
        if (ok) good += 1; else bad += 1;
        Log.println(ok ? Log.INFO : Log.ERROR, T, (ok ? "ok " : "BAD ") + name + more);
    }

    /** Waits until both agree. `want` null: on whatever it is. `mirror` false: the keyboard has something else on purpose. */
    private void check(String name, int which, String want, boolean mirror) {
        final long end = System.currentTimeMillis() + 4000;
        String control = "", sel = "";
        String[] k = {"", ""};
        int calm = 0;
        while (calm < 3 && System.currentTimeMillis() < end) {
            sync();
            final int[] s = new int[2];
            final byte[] b = get(which, s);
            if (b == null) break;
            k = keyboard();
            control = new String(b, StandardCharsets.UTF_8);
            sel = units(b, s[0]) + "," + units(b, s[1]);
            final boolean same = (want == null || control.equals(want)) && (!mirror || (control.equals(k[0]) && sel.equals(k[1])));
            calm = same ? calm + 1 : 0;
            nap(60);
        }
        result(calm >= 3, name, calm >= 3 ? "" : "\n control '" + cut(control) + "' " + sel + "\n keyboard '" + cut(k[0]) + "' " + k[1]
                + "\n expected '" + (want == null ? "(the same)" : cut(want)) + "'");
    }

    private static String cut(String s) {
        return s.length() <= 160 ? s : s.substring(0, 80) + "..." + s.substring(s.length() - 70) + " (" + s.length() + ")";
    }

    private void begin(int which, String text) {
        focus(which);
        set(which, utf8(text));
        nap(500);
        sync();
        final int n = text.length();
        go(c -> c.setSelection(n, n));
        nap(150);
    }

    private void words(int which) {
        begin(which, "");
        for (int i = 1; i <= 5; ++i) compose("hello".substring(0, i));
        commit("hello ");
        check("english " + which, which, "hello ", true);
        for (String s : new String[] {"n", "ni", "ni h", "ni ha", "ni hao"}) compose(s);
        check("pinyin composing " + which, which, "hello ni hao", true);
        commit("你好");
        check("pinyin " + which, which, "hello 你好", true);
        compose("ㅎ"); compose("하"); compose("한"); finish(); compose("ㄱ"); compose("그"); compose("글"); finish();
        check("korean " + which, which, "hello 你好한글", true);
        compose("か"); compose("かん"); compose("かんじ"); compose("漢字"); commit("漢字");
        check("kanji " + which, which, "hello 你好한글漢字", true);
        region(0, 5); compose("Hallo"); finish();
        check("a word again " + which, which, "Hallo 你好한글漢字", true);
        compose("quick"); compose(""); finish();
        check("given up " + which, which, "Hallo 你好한글漢字", true);
        select(5, 5); commit("!"); select(7, 9); commit("您");
        check("in the middle " + which, which, "Hallo! 您한글漢字", true);
        del(1, 1);
        check("around the caret " + which, which, "Hallo! 글漢字", true);
        begin(which, "x");
        commit("👍🏽"); commit("🇨🇳"); commit("👨‍👩‍👧"); commit("é");
        check("emoji " + which, which, "x👍🏽🇨🇳👨‍👩‍👧é", true);
        delCp(1, 0); delCp(5, 0); delCp(1, 0);
        check("emoji deleted " + which, which, "x👍🏽🇨", true);
        del(4, 0);
        check("units deleted " + which, which, "x👍", true);
        key(KeyEvent.KEYCODE_DEL);
        check("delete key " + which, which, "x", true);
        key(KeyEvent.KEYCODE_A); key(KeyEvent.KEYCODE_B);
        check("letter keys " + which, which, "xab", true);
    }

    private void fast(int which) {
        final StringBuilder want = new StringBuilder();
        begin(which, "");
        for (int w = 0; w < 120; ++w) {
            final String word = w % 3 == 0 ? "好" + w : w % 3 == 1 ? "word" + w : "é" + w;
            for (int i = 1; i <= word.length(); ++i) compose(word.substring(0, i));
            commit(word + " ");
            want.append(word).append(' ');
        }
        check("fast " + which, which, want.toString(), true);
    }

    private void random(int which, int steps, long seed) {
        final String[] p = {"a", "b ", "é", "你", "好", "😀", "ab你😀", "", "word"};
        final Random r = new Random(seed);
        begin(which, "");
        for (int i = 0; i < steps; ++i) {
            final String s = p[r.nextInt(p.length)];
            final int x = r.nextInt(40), y = r.nextInt(40);
            switch (r.nextInt(9)) {
                case 0: commit(s); break;
                case 1: case 2: compose(s); break;
                case 3: finish(); break;
                case 4: del(r.nextInt(3), r.nextInt(3)); break;
                case 5: delCp(r.nextInt(3), r.nextInt(3)); break;
                case 6: go(c -> { int n = ((BaseInputConnection) c).getEditable().length(); c.setSelection(Math.min(x, n), Math.min(y, n)); }); break;
                case 7: go(c -> { int n = ((BaseInputConnection) c).getEditable().length(); c.setComposingRegion(Math.min(x, n), Math.min(y, n)); }); break;
                default: go(c -> { c.beginBatchEdit(); c.commitText(s, 1); c.deleteSurroundingText(1, 0); c.commitText("q", 1); c.endBatchEdit(); }); break;
            }
            if (i % 100 == 99) check("random " + which + " step " + (i + 1), which, null, true);
        }
    }

    private void password() {
        begin(PASSWORD, "");
        commit("a"); commit("b"); commit("c"); commit("d");
        check("password", PASSWORD, "abcd", false);
        select(2, 2); commit("é"); commit("X");
        check("password, not ASCII in the middle", PASSWORD, "abéXcd", false);
        nap(900);
        commit("你"); commit("Y"); commit("😀"); commit("Z");
        check("password, more of it", PASSWORD, "abéX你Y😀Zcd", false);
        del(1, 0); commit("1");
        check("password, one deleted", PASSWORD, "abéX你Y😀1cd", false);
        compose("k"); compose("ké"); compose("kéy"); finish();
        check("password composed", PASSWORD, "abéX你Y😀1kéycd", false);
    }

    private void application() {
        begin(TEN, "");
        for (int i = 0; i < 20; ++i) commit(String.valueOf(i % 10));
        check("ten characters", TEN, "0123456789", true);
        begin(TEN, "");
        compose("abcdefgh"); compose("abcdefghijklm"); commit("abcdefghijklmnop");
        check("ten composed", TEN, null, true);
        begin(FIELD, "one");
        compose("two");
        nap(100);
        set(FIELD, utf8("the application"));
        check("the application writes while something is composed", FIELD, "the application", true);
        commit("!");
        check("and it goes on", FIELD, null, true);
        begin(AREA, "short");
        begin(AREA, "a much longer text than before, and the caret goes to its end");
        commit(" here");
        check("area written by the application, then typed", AREA, "a much longer text than before, and the caret goes to its end here", true);
        begin(AREA, "");
        commit("z");
        check("area emptied by the application, then typed", AREA, "z", true);
    }

    /** What the keyboard still says about the control before must not get into the next one (KI-2259). */
    private void changeOfControl() {
        for (int i = 0; i < 40; ++i) {
            set(FIELD, utf8("FIELD"));
            set(AREA, utf8("the area keeps its own text"));
            focus(FIELD);
            nap(250);
            for (int k = 0; k < 30; ++k) commit(".");
            focus(AREA);
            for (int k = 0; k < 30; ++k) commit(",");
            nap(400);
            final String area = text(AREA), field = text(FIELD);
            result(area.replaceAll("[.,]", "").equals("the area keeps its own text") && field.replaceAll("[.,]", "").equals("FIELD"),
                    "another control, round " + i, ": area '" + cut(area) + "' field '" + cut(field) + "'");
        }
        focus(FIELD);
        nap(700);
        set(FIELD, utf8("back"));
        nap(300);
        check("after changing controls quickly", FIELD, "back", true);
    }

    private void longText() {
        final StringBuilder doc = new StringBuilder();
        while (doc.length() < 9000) doc.append("第").append(doc.length()).append("行 line\n");
        begin(AREA, doc.toString());
        nap(900);
        final int[] s = new int[2];
        final byte[] b = get(AREA, s);
        if (b == null) {
            result(false, "long text", ": not readable");
            return;
        }
        final int at = units(b, s[0]);
        final String before = doc.substring(0, at), after = doc.substring(at);
        final StringBuilder in = new StringBuilder();
        for (int round = 0; round < 6; ++round) {
            for (int w = 0; w < 60; ++w) {
                final String word = "长" + round + "-" + w;
                compose(word.substring(0, 1)); compose(word); commit(word + " ");
                in.append(word).append(' ');
            }
            nap(round % 2 == 0 ? 900 : 50);
        }
        check("long text, caret at " + at, AREA, before + in + after, false);
    }

    /**
     * One letter after a pause of about half a second, which is when the keyboard is given another part of a long text: some of them are
     * written just before it has it (KI-2273).
     */
    private void asThePartMoves() {
        final int rounds = 60;
        final StringBuilder doc = new StringBuilder();
        while (doc.length() < 9000) doc.append("line ").append(doc.length()).append('\n');
        final String text = doc.toString();
        int lost = 0;
        for (int i = 0; i < rounds; ++i) {
            begin(AREA, text);
            go(c -> { final int n = ((BaseInputConnection) c).getEditable().length(); c.setSelection(n - 100, n - 100); });
            nap(500 + i);
            commit("#"); commit("#");
            nap(200);
            if (text(AREA).length() != text.length() + 2) lost += 1;
        }
        result(lost == 0, "a letter as the part moves", ": lost in " + lost + " of " + rounds);
    }

    /** A window without controls, as somebody has it who writes their own: all of the text comes as events. */
    private void plain() {
        openPlain();
        nap(1500);
        compose("n"); compose("ni"); commit("你");
        compose("h"); compose("hi"); commit("hi ");
        compose("ab"); finish();
        commit("é");
        nap(500);
        final String heard = new String(heard(false), StandardCharsets.UTF_8), composed = new String(heard(true), StandardCharsets.UTF_8);
        result(heard.equals("你hi abé") && composed.isEmpty(), "without a mirror", ": '" + heard + "' composed '" + composed + "'");
    }

    @Override
    public void run() {
        nap(4000);
        if (!ui) {
            plain();
        } else if (!focus(TEN)) {
            result(false, "the controls", ": there are none");
        } else {
            words(FIELD);
            words(AREA);
            fast(FIELD);
            fast(AREA);
            password();
            application();
            changeOfControl();
            longText();
            asThePartMoves();
            random(FIELD, 1500, 1);
            random(AREA, 1500, 2);
        }
        Log.i(T, "DONE good=" + good + " bad=" + bad);
    }
}
