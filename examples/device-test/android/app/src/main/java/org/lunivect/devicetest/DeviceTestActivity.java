package org.lunivect.devicetest;

import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import com.google.androidgamesdk.GameActivity;

/**
 * examples/device-test on Android. tools/android/device_test.py starts it:
 *
 * am start -n org.lunivect.devicetest/.DeviceTestActivity --es args "--self-test --hold"
 *
 * What the program asks the system for goes through ask(), see device_android.c and SystemSide.
 */
public class DeviceTestActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_device_test");
    }

    private static native void nativeStart(byte[] arguments);

    private SystemSide system;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        final String arguments = getIntent() != null ? getIntent().getStringExtra("args") : null;
        system = new SystemSide(this);
        nativeStart(SystemSide.utf8(arguments != null ? arguments : ""));
        super.onCreate(savedInstanceState);
    }

    /** The variables of the program are for one run. */
    @Override
    protected void onDestroy() {
        super.onDestroy();
        System.exit(0);
    }

    /* The window of the system for choosing a file is an activity, and the program stands still behind it: what is chosen there is said
     * before, and it closes by itself. */
    private int asked;
    private Uri chosen;
    private boolean expected, came;

    @Override
    @SuppressWarnings("deprecation")
    public void startActivityForResult(Intent intent, int code, Bundle options) {
        final String what = intent.getAction();
        super.startActivityForResult(intent, code, options);
        if (!expected || !(Intent.ACTION_OPEN_DOCUMENT.equals(what) || Intent.ACTION_CREATE_DOCUMENT.equals(what))) return;
        expected = false;
        asked = code;
        closeIt();
    }

    private void closeIt() {
        mSurfaceView.postDelayed(() -> {
            if (hasWindowFocus()) {                          /* it comes from another program, and takes its time */
                closeIt();
                return;
            }
            came = true;
            finishActivity(asked);
        }, 1500);
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        final Uri instead = code == asked ? chosen : null;
        if (code == asked) asked = 0;
        if (instead != null) super.onActivityResult(code, RESULT_OK, new Intent().setData(instead));
        else super.onActivityResult(code, result, data);
    }

    /** What will be chosen the next time; null: it is closed without. */
    boolean expect(Uri what) {
        chosen = what;
        expected = true;
        came = false;
        return true;
    }

    /** It has been there since. */
    boolean came() {
        return came;
    }

    /** Called by device_android.c, on any thread. The first byte of the answer is one of SystemSide's. */
    byte[] ask(String what, byte[] text, float[] at) {
        return system.ask(what, new String(text, java.nio.charset.StandardCharsets.UTF_8), at);
    }

    /** What a keyboard gets to write with; null while none is open. */
    InputConnection connection() {
        return mSurfaceView.onCreateInputConnection(new EditorInfo());
    }

    /** What the program has told the keyboard about its text. */
    EditorInfo editor() {
        return mSurfaceView.getEditorInfo();
    }
}
