package org.lunivect.hello;

import android.os.Bundle;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import com.google.androidgamesdk.GameActivity;

public class HelloActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_android_hello");
    }

    private static native void nativeSetUiMode(boolean enabled);
    private static native void nativeSetTestFlags(boolean longText, boolean searchIme);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        boolean uiMode = getIntent() != null && getIntent().getBooleanExtra("ui_mode", false);
        boolean longText = getIntent() != null && getIntent().getBooleanExtra("long_text", false);
        boolean searchIme = getIntent() != null && getIntent().getBooleanExtra("search_ime", false);
        nativeSetUiMode(uiMode);
        nativeSetTestFlags(longText, searchIme);
        boolean imeProbe = getIntent() != null && getIntent().getBooleanExtra("ime_probe", false);
        if (imeProbe) ImeProbe.enable();
        super.onCreate(savedInstanceState);
        if (imeProbe) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            new ImeProbe(this, uiMode).start();
        }
    }

    /** What a keyboard gets to write with; null while none is open. */
    InputConnection connection() {
        return mSurfaceView.onCreateInputConnection(new EditorInfo());
    }
}
