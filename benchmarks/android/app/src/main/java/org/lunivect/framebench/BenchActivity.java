package org.lunivect.framebench;

import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;
import com.google.androidgamesdk.GameActivity;

/**
 * am start -n org.lunivect.framebench/.BenchActivity --es backend gles3 --es args "--scene all --seconds 8 --effects" [--es mode best]
 *
 * "--es mode best" asks for the display mode with the highest refresh rate; without it the system chooses, as for every application that
 * says nothing. What the display does is in the log before and after.
 */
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
        tellDisplay("at the start");
        if ("best".equals(getIntent().getStringExtra("mode"))) askForBest();
        getWindow().getDecorView().postDelayed(() -> tellDisplay("3 s later"), 3000);
    }

    private Display display() {
        return Build.VERSION.SDK_INT >= 30 ? getDisplay() : getWindowManager().getDefaultDisplay();
    }

    private void tellDisplay(String when) {
        Display d = display();
        if (d == null) return;
        StringBuilder all = new StringBuilder();
        for (Display.Mode m : d.getSupportedModes()) {
            all.append(' ').append(m.getPhysicalWidth()).append('x').append(m.getPhysicalHeight()).append('@').append(m.getRefreshRate());
        }
        Log.i("LunivectBench", "display " + when + ": " + d.getRefreshRate() + " Hz, mode " + d.getMode().getRefreshRate() + " Hz of" + all);
    }

    private void askForBest() {
        Display d = display();
        if (d == null) return;
        Display.Mode now = d.getMode(), best = now;
        for (Display.Mode m : d.getSupportedModes()) {
            boolean same = m.getPhysicalWidth() == now.getPhysicalWidth() && m.getPhysicalHeight() == now.getPhysicalHeight();
            if (same && m.getRefreshRate() > best.getRefreshRate()) best = m;
        }
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(attributes);
        Log.i("LunivectBench", "asked for " + best.getRefreshRate() + " Hz");
    }
}
