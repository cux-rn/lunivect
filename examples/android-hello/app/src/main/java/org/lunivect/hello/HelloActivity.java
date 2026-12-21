package org.lunivect.hello;

import android.os.Bundle;
import com.google.androidgamesdk.GameActivity;

public class HelloActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_android_hello");
    }

    private static native void nativeSetUiMode(boolean enabled);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        boolean uiMode = getIntent() != null && getIntent().getBooleanExtra("ui_mode", false);
        nativeSetUiMode(uiMode);
        super.onCreate(savedInstanceState);
    }
}
