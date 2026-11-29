package com.gravityport.app;

import android.os.Bundle;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;

/** EXPERIMENTAL 120 fps build of the game (libgravityport120.so, gen120): also asks the system for the panel's 120 Hz display mode. */
public class Game120Activity extends MainActivity {
    static {
        System.loadLibrary("gravityport120");
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        try {
            Display d = getWindowManager().getDefaultDisplay();
            Display.Mode cur = d.getMode();
            Display.Mode best = null;
            for (Display.Mode m : d.getSupportedModes()) {
                if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight()) continue;
                if (m.getRefreshRate() < 119f) continue;
                if (best == null || m.getRefreshRate() > best.getRefreshRate()) best = m;
            }
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            if (best != null) lp.preferredDisplayModeId = best.getModeId();
            lp.preferredRefreshRate = 120f;
            getWindow().setAttributes(lp);
            Log.i("GravityRush", "120 fps: display mode " + cur + " -> preferred " + best);
        } catch (Throwable t) {
            Log.w("GravityRush", "120 Hz mode request failed: " + t);
        }
    }
}
