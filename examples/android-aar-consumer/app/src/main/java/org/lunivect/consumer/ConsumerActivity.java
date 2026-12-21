package org.lunivect.consumer;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

public final class ConsumerActivity extends Activity {
    static {
        System.loadLibrary("lunivect");
        System.loadLibrary("lnv_consumer");
    }

    private static native int nativeProbeLunivect();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        int ver = nativeProbeLunivect();
        TextView tv = new TextView(this);
        tv.setText("Lunivect Prefab AAR version=0x" + Integer.toHexString(ver));
        setContentView(tv);
    }
}
