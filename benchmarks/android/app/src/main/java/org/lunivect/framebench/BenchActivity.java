package org.lunivect.framebench;

import android.os.Bundle;
import android.view.WindowManager;
import com.google.androidgamesdk.GameActivity;

/** am start -n org.lunivect.framebench/.BenchActivity --es backend gles3 --es args "--scene all --seconds 8 --effects" */
public class BenchActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_frame_bench");
    }

    private static native void nativeSetArguments(String backend, String arguments);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        String backend = getIntent().getStringExtra("backend");
        String arguments = getIntent().getStringExtra("args");
        nativeSetArguments(backend != null ? backend : "", arguments != null ? arguments : "");
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }
}
