package org.lunivect.example.permission;

import android.Manifest;
import android.content.pm.PackageManager;
import android.os.Bundle;

import com.google.androidgamesdk.GameActivity;

/** What only Java can ask the system for. main.c calls allowed() and ask(). */
public final class MainActivity extends GameActivity {
    static {
        System.loadLibrary("permission");
    }

    private native void nativeHello();

    @Override
    protected void onCreate(Bundle state) {
        nativeHello();                      // before super: that starts lnv_android_main
        super.onCreate(state);
    }

    /** From any thread. */
    @androidx.annotation.Keep
    boolean allowed() {
        return checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    /** From any thread. The system shows its question, or nothing if the user has said "never". */
    @androidx.annotation.Keep
    void ask() {
        runOnUiThread(() -> requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, 1));
    }
}
