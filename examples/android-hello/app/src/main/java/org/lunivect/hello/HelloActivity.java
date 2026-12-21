package org.lunivect.hello;

import android.os.Bundle;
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
        super.onCreate(savedInstanceState);
    }
}
