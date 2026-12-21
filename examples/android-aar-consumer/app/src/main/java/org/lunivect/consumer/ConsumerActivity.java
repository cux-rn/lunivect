package org.lunivect.consumer;

import com.google.androidgamesdk.GameActivity;

public final class ConsumerActivity extends GameActivity {
    static {
        System.loadLibrary("lnv_consumer");
    }
}
