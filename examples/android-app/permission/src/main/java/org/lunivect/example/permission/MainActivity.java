package org.lunivect.example.permission;

import android.Manifest;
import android.content.pm.PackageManager;

import org.lunivect.app.LnvActivity;

/** What only Java can ask the system for. main.c calls allowed() and ask(). */
public final class MainActivity extends LnvActivity {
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
