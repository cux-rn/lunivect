/*
 * Lunivect App - GameActivity subclass that holds the starting window until the first frame
 * is presented (KI-2410). Custom Activity subclasses can either extend LnvActivity or extend
 * GameActivity directly and call LnvFirstFrame.hold(this) from onCreate.
 * SPDX-License-Identifier: MIT
 */
package org.lunivect.app;

import android.os.Bundle;

import com.google.androidgamesdk.GameActivity;

public class LnvActivity extends GameActivity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LnvFirstFrame.hold(this);
    }
}
