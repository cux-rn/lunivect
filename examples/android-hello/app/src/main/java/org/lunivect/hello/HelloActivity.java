package org.lunivect.hello;

import com.google.androidgamesdk.GameActivity;

public class HelloActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_android_hello");
    }
}
