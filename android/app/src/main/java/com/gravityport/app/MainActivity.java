package com.gravityport.app;

import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.PopupWindow;
import android.widget.TextView;
import android.widget.Toast;
import android.app.AlertDialog;

import androidx.core.content.FileProvider;

import java.io.File;
import java.util.ArrayList;

/** Base game activity. The concrete subclasses (Game30Activity / Game60Activity) load the matching native library
 *  (they differ only in the generated game code: stock 30 fps or the 60 fps patch set); the JNI methods below are
 *  bound to this class. Runs in the ":game" process. */
public class MainActivity extends NativeActivity {

    private static final String LOG_FILE_NAME = "gravityport.log";

    private PopupWindow shareOverlayPopup;
    private PopupWindow fpsPopup;
    private TextView fpsText;
    private final Handler fpsHandler = new Handler(Looper.getMainLooper());
    private long fpsLastCount;
    private long fpsLastMs;
    private AlertDialog menuDialog;
    private DisplayManager displayManager;
    private DisplayManager.DisplayListener displayListener;

    /** Called from native code (any thread): short on-screen message, e.g. missing game data. */
    public void showToast(final String msg) {
        runOnUiThread(() -> Toast.makeText(this, msg, Toast.LENGTH_LONG).show());
    }

    // ---- savedata slot picker (native plat_savedata_pick -> here -> nativePickResult) ----
    private native void nativePickResult(int slot);
    private SavePicker savePicker;

    /** Called from native code (any thread): open the Load / Save slot list over the game. mode 1 = save, 2 = load. */
    public void showSavePicker(final int mode, final int focus, final int[] ids, final int[] exists, final String[] titles, final String[] subs,
                               final String[] details, final String[] dates, final String[] icons) {
        runOnUiThread(() -> {
            if (savePicker != null) savePicker.dismiss();
            if (gameMenu != null && gameMenu.isOpen()) gameMenu.close();
            final SavePicker[] self = new SavePicker[1];
            self[0] = new SavePicker(this, mode, focus, ids, exists, titles, subs, details, dates, icons, slot -> {
                if (savePicker == self[0]) savePicker = null;
                applyImmersiveMode();
                nativePickResult(slot);
            });
            savePicker = self[0];
            savePicker.show();
        });
    }

    /** Called from native code: the game aborted the dialog */
    public void hideSavePicker() {
        runOnUiThread(() -> {
            if (savePicker != null) savePicker.dismiss();
            savePicker = null;
        });
    }

    /** Called from native code (gamepad / D-pad / Back while the picker is open): SavePicker.UP.. CANCEL */
    public void pickerKey(final int cmd) {
        runOnUiThread(() -> {
            if (savePicker != null) savePicker.key(cmd);
        });
    }

    private native void nativeFlushLog();
    private native void nativeLogLine(String s);
    private native String nativeGetLogPath();
    private native void nativeSetDisplayRotation(int rotation);
    private native void nativeRecenterMotion();
    private native boolean nativeShouldShowRecenterButton();
    private native long nativeGetPresentCount();
    private native void nativeTouchButton(int id, boolean down);
    private native void nativeTouchStick(int which, float x, float y, boolean active);

    // ---- on-screen touch controls + overlay button visibility (settings: LauncherActivity.P_TOUCH / P_HIDE_OVERLAY) ----
    private TouchControls touchControls;
    private android.hardware.input.InputManager.InputDeviceListener padListener;

    /** "auto" (on when no gamepad is connected), "on" or "off". gr_env.txt GR_TOUCH_CONTROLS wins over the saved setting. */
    private String touchMode() {
        String m = envString("GR_TOUCH_CONTROLS", null);
        if (m == null) m = getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).getString(LauncherActivity.P_TOUCH, "auto");
        m = m.trim().toLowerCase(java.util.Locale.ROOT);
        if (m.equals("1") || m.equals("on")) return "on";
        if (m.equals("0") || m.equals("off")) return "off";
        return "auto";
    }

    private boolean hideOverlayButtons() {
        return getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).getBoolean(LauncherActivity.P_HIDE_OVERLAY, false)
                || envFlag("GR_HIDE_OVERLAY", false);
    }

    /** value of KEY=... in gr_settings.txt / gr_env.txt (gr_env.txt wins), else def */
    private String envString(String key, String def) {
        String v = def;
        File dir = getExternalFilesDir(null);
        if (dir == null) return v;
        for (String fn : new String[] {"gr_settings.txt", "gr_env.txt"}) {
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(dir, fn)))) {
                String ln;
                while ((ln = r.readLine()) != null) {
                    ln = ln.trim();
                    if (ln.startsWith(key + "=")) v = ln.substring(key.length() + 1).trim();
                }
            } catch (java.io.IOException ignored) {
            }
        }
        return v;
    }

    private void updateTouchControls() {
        if (isFinishing() || isDestroyed()) return;
        String mode = touchMode();
        boolean want = mode.equals("on") || (mode.equals("auto") && !TouchControls.gamepadConnected());
        if (touchControls == null) {
            touchControls = new TouchControls(this, new TouchControls.Sink() {
                @Override public void button(int id, boolean down) {
                    try { nativeTouchButton(id, down); } catch (UnsatisfiedLinkError ignored) { }
                }
                @Override public void stick(int which, float x, float y, boolean active) {
                    try { nativeTouchStick(which, x, y, active); } catch (UnsatisfiedLinkError ignored) { }
                }
            });
        }
        if (want) {
            if (!touchControls.isShown()) touchControls.show();
        } else {
            touchControls.hide();
        }
        if (padListener == null) {
            padListener = TouchControls.listen(this, () -> getWindow().getDecorView().post(this::updateTouchControls));
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        CrashDiag.onAppStart(this);   // before the native thread rotates gravityport.log
        CrashDiag.installHandler(this, s -> { try { nativeLogLine(s); } catch (Throwable ignored) { } });
        extractShaders();   // before the native thread starts
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        applyPerformanceHints();
        applyImmersiveMode();
        registerDisplayRotationListener();
        pushDisplayRotation();
        scheduleOverlayControls();
        registerBackHandler();
        getWindow().getDecorView().post(this::setupGameMenu);
        showLoadingOverlay();
    }

    /** Fallback: the launcher's loading screen normally extracts the shaders (with progress); this is a no-op when they are current. */
    private void extractShaders() {
        ShaderStore.ensure(this, null);
    }

    private static File metaDir(File dir) {
        File m = new File(dir, "meta");
        m.mkdirs();
        return m;
    }

    /** true if KEY=1 in gr_settings.txt / gr_env.txt (gr_env.txt wins), else def */
    private boolean envFlag(String key, boolean def) {
        boolean v = def;
        File dir = getExternalFilesDir(null);
        if (dir == null) {
            return v;
        }
        for (String fn : new String[] {"gr_settings.txt", "gr_env.txt"}) {
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(dir, fn)))) {
                String ln;
                while ((ln = r.readLine()) != null) {
                    ln = ln.trim();
                    if (ln.startsWith(key + "=")) {
                        v = !ln.substring(key.length() + 1).trim().equals("0");
                    }
                }
            } catch (java.io.IOException ignored) {
            }
        }
        return v;
    }

    /** Sustained performance mode (optional: GR_SUSTAINED=1) and Game Mode state (API 33+). */
    private void applyPerformanceHints() {
        try {
            if (envFlag("GR_SUSTAINED", false)) {
                getWindow().setSustainedPerformanceMode(true);
            }
        } catch (Throwable ignored) {
        }
        setGameState(true);
    }

    private void setGameState(boolean playing) {
        if (Build.VERSION.SDK_INT < 33) {
            return;
        }
        try {
            android.app.GameManager gm = getSystemService(android.app.GameManager.class);
            if (gm != null) {
                gm.setGameState(new android.app.GameState(false,
                        playing ? android.app.GameState.MODE_GAMEPLAY_UNINTERRUPTIBLE : android.app.GameState.MODE_NONE));
            }
        } catch (Throwable ignored) {
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        setGameState(true);
        applyImmersiveMode();
        pushDisplayRotation();
        scheduleOverlayControls();
        updateFpsOverlay();
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        try { nativeLogLine("Java onTrimMemory level=" + level); } catch (Throwable ignored) { }
        android.util.Log.w("GravityPort", "onTrimMemory level=" + level);
    }

    @Override
    public void onLowMemory() {
        super.onLowMemory();
        try { nativeLogLine("Java onLowMemory"); } catch (Throwable ignored) { }
        android.util.Log.w("GravityPort", "onLowMemory");
    }

    @Override
    protected void onStop() {
        try { nativeFlushLog(); } catch (Throwable ignored) { }
        super.onStop();
    }

    @Override
    protected void onPause() {
        try { nativeFlushLog(); } catch (Throwable ignored) { }
        if (touchControls != null) touchControls.hide();
        setGameState(false);
        fpsHandler.removeCallbacksAndMessages(null);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        if (touchControls != null) touchControls.hide();
        fpsHandler.removeCallbacksAndMessages(null);
        loadHandler.removeCallbacksAndMessages(null);
        if (gameMenu != null) gameMenu.dismissNow();
        if (loadingPopup != null) {
            try { loadingPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
            loadingPopup = null;
        }
        if (fpsPopup != null) {
            try { fpsPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
            fpsPopup = null;
        }
        unregisterDisplayRotationListener();
        if (shareOverlayPopup != null) {
            try {
                shareOverlayPopup.dismiss();
            } catch (IllegalArgumentException ignored) {
            }
            shareOverlayPopup = null;
        }
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
            pushDisplayRotation();
        }
    }

    private void registerDisplayRotationListener() {
        displayManager = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        if (displayManager == null) {
            return;
        }
        displayListener = new DisplayManager.DisplayListener() {
            @Override
            public void onDisplayAdded(int displayId) {
            }

            @Override
            public void onDisplayRemoved(int displayId) {
            }

            @Override
            public void onDisplayChanged(int displayId) {
                Display d = getCurrentDisplay();
                if (d == null || d.getDisplayId() == displayId) {
                    pushDisplayRotation();
                }
            }
        };
        displayManager.registerDisplayListener(displayListener, new Handler(Looper.getMainLooper()));
    }

    private void unregisterDisplayRotationListener() {
        if (displayManager != null && displayListener != null) {
            try {
                displayManager.unregisterDisplayListener(displayListener);
            } catch (Exception ignored) {
            }
            displayListener = null;
        }
    }

    @SuppressWarnings("deprecation")
    private Display getCurrentDisplay() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Display d = getDisplay();
                if (d != null) {
                    return d;
                }
            } catch (UnsupportedOperationException ignored) {
            }
        }
        WindowManager wm = getWindowManager();
        return wm != null ? wm.getDefaultDisplay() : null;
    }

    private void pushDisplayRotation() {
        Display d = getCurrentDisplay();
        int rot = (d != null) ? d.getRotation() : Surface.ROTATION_90;
        try {
            nativeSetDisplayRotation(rot);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveMode() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            View decorView = getWindow().getDecorView();
            decorView.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN);
        }
    }

    private void scheduleOverlayControls() {
        final View decorView = getWindow().getDecorView();
        decorView.post(this::showOverlayControls);
        decorView.post(this::updateTouchControls);
    }

    private Button makeOverlayButton(int textResId) {
        Button btn = new Button(this);
        btn.setText(textResId);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        btn.setAllCaps(false);
        btn.setFocusable(false);
        btn.setFocusableInTouchMode(false);

        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xCC182436);
        bg.setCornerRadius(dpToPx(8));
        bg.setStroke(dpToPx(1), 0xE656B6F7);
        btn.setBackground(bg);

        int padH = dpToPx(12);
        int padV = dpToPx(6);
        btn.setPadding(padH, padV, padH, padV);
        btn.setMinimumHeight(0);
        btn.setMinimumWidth(0);
        return btn;
    }

    private void showOverlayControls() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        View decorView = getWindow().getDecorView();
        if (decorView.getWindowToken() == null) {
            decorView.post(this::showOverlayControls);
            return;
        }
        if (shareOverlayPopup != null && shareOverlayPopup.isShowing()) {
            return;
        }
        if (hideOverlayButtons()) {
            return;   // Share Log / Recenter stay available in the Back-hold menu
        }

        // NativeActivity calls getWindow().takeSurface(this), so Views inside DecorView
        // are not drawn; a non-focusable PopupWindow renders reliably on top.
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);

        boolean showRecenter = true;
        try {
            showRecenter = nativeShouldShowRecenterButton();
        } catch (UnsatisfiedLinkError ignored) {
        }

        if (showRecenter) {
            Button recenterButton = makeOverlayButton(R.string.recenter_gyro);
            recenterButton.setOnClickListener(v -> recenterGyro());
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.setMarginEnd(dpToPx(8));
            row.addView(recenterButton, lp);
        }

        Button shareButton = makeOverlayButton(R.string.share_log);
        shareButton.setOnClickListener(v -> shareLogFile());
        shareButton.setOnLongClickListener(v -> {
            recenterGyro();
            return true;
        });
        row.addView(shareButton);

        PopupWindow popup = new PopupWindow(
                row,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                false);
        popup.setTouchable(true);
        popup.setOutsideTouchable(false);
        popup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        popup.setElevation(dpToPx(4));

        int margin = dpToPx(16);
        popup.showAtLocation(decorView, Gravity.TOP | Gravity.END, margin, margin);
        shareOverlayPopup = popup;
    }

    private void recenterGyro() {
        try {
            nativeRecenterMotion();
        } catch (UnsatisfiedLinkError ignored) {
        }
        Toast.makeText(this, "Gyro recentered", Toast.LENGTH_SHORT).show();
    }

    private void shareLogFile() {
        try {
            nativeFlushLog();
        } catch (UnsatisfiedLinkError ignored) {
        }

        File logFile = null;
        try {
            String nativePath = nativeGetLogPath();
            if (nativePath != null && !nativePath.isEmpty()) {
                logFile = new File(nativePath);
            }
        } catch (UnsatisfiedLinkError ignored) {
        }

        if (logFile == null) {
            File extDir = getExternalFilesDir(null);
            if (extDir != null) {
                logFile = new File(extDir, LOG_FILE_NAME);
            }
        }

        if (logFile == null || !logFile.exists() || logFile.length() == 0) {
            Toast.makeText(this, "Log file not available yet", Toast.LENGTH_SHORT).show();
            return;
        }

        try {
            Uri uri = FileProvider.getUriForFile(
                    this, getPackageName() + ".fileprovider", logFile);
            Intent sendIntent = new Intent(Intent.ACTION_SEND);
            sendIntent.setType("text/plain");
            sendIntent.putExtra(Intent.EXTRA_STREAM, uri);
            sendIntent.putExtra(Intent.EXTRA_SUBJECT, "Gravity Rush Log");
            sendIntent.putExtra(Intent.EXTRA_TEXT, "Gravity Rush diagnostic log");
            sendIntent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(sendIntent, getString(R.string.share_log)));
        } catch (IllegalArgumentException | ActivityNotFoundException e) {
            Toast.makeText(this, "Unable to share log: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    /** newest <files>/gxm_drawlog_N.txt written by the native draw ring, or null */
    private File latestCapture() {
        File dir = getExternalFilesDir(null);
        File[] fs = dir == null ? null : dir.listFiles((d, n) -> n.startsWith("gxm_drawlog_") && n.endsWith(".txt"));
        File best = null;
        if (fs != null) for (File f : fs) if (f.length() > 0 && (best == null || f.lastModified() > best.lastModified())) best = f;
        return best;
    }

    /** Menu item: asks the native draw ring (GXM_DRAWRING=1 via Settings > Graphics debug) to dump the last ~2 s of draw calls. Use right after the effect was on screen. */
    private void captureEffectsLog() {
        File dir = getExternalFilesDir(null);
        boolean on = false;
        try {
            File st = new File(dir, "gr_settings.txt");
            if (st.exists()) on = new String(java.nio.file.Files.readAllBytes(st.toPath())).contains("GXM_DRAWRING=1");
        } catch (Exception ignored) {
        }
        if (dir == null || !on) {
            Toast.makeText(this, "Enable Settings > Graphics debug > Effects capture first, then restart the game", Toast.LENGTH_LONG).show();
            return;
        }
        final long asked = System.currentTimeMillis() - 1000;
        try {
            new File(dir, "gxm_trigger").createNewFile();
            Toast.makeText(this, "Capturing effects log... close the menu; it will open a share screen", Toast.LENGTH_LONG).show();
        } catch (java.io.IOException e) {
            Toast.makeText(this, "Capture failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            return;
        }
        // ponytail: poll for the native dump (written a few frames after the menu closes), 20 s cap
        final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        h.postDelayed(new Runnable() {
            int tries = 0;
            @Override public void run() {
                File cap = latestCapture();
                if (cap != null && cap.lastModified() >= asked && !new File(dir, "gxm_trigger").exists()) {
                    h.postDelayed(() -> shareCapture(cap), 500);   // let the writer finish
                } else if (++tries < 40) {
                    h.postDelayed(this, 500);
                } else {
                    Toast.makeText(MainActivity.this, "Effects capture not written; make sure the game is running (menu closed) and try again", Toast.LENGTH_LONG).show();
                }
            }
        }, 500);
    }

    private void shareCapture(File cap) {
        try {
            Uri uri = FileProvider.getUriForFile(this, getPackageName() + ".fileprovider", cap);
            Intent i = new Intent(Intent.ACTION_SEND);
            i.setType("text/plain");
            i.putExtra(Intent.EXTRA_STREAM, uri);
            i.putExtra(Intent.EXTRA_SUBJECT, "Gravity Rush effects capture");
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(i, "Share effects capture"));
        } catch (IllegalArgumentException | ActivityNotFoundException e) {
            Toast.makeText(this, "Unable to share capture: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    // ---------------------------------------------------------------- FPS overlay
    private boolean fpsOverlayWanted() {
        return getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).getBoolean(LauncherActivity.P_FPS, false);
    }

    private void setFpsOverlayWanted(boolean on) {
        getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).edit().putBoolean(LauncherActivity.P_FPS, on).apply();
        updateFpsOverlay();
    }

    private void updateFpsOverlay() {
        fpsHandler.removeCallbacksAndMessages(null);
        if (!fpsOverlayWanted()) {
            if (fpsPopup != null) {
                try { fpsPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
                fpsPopup = null;
            }
            return;
        }
        final View decorView = getWindow().getDecorView();
        if (decorView.getWindowToken() == null) {
            fpsHandler.postDelayed(this::updateFpsOverlay, 200);
            return;
        }
        if (fpsPopup == null) {
            fpsText = new TextView(this);
            fpsText.setTextColor(Color.WHITE);
            fpsText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
            fpsText.setTypeface(android.graphics.Typeface.MONOSPACE);
            fpsText.setBackgroundColor(0x99000000);
            fpsText.setPadding(dpToPx(8), dpToPx(2), dpToPx(8), dpToPx(2));
            fpsText.setText("-- fps");
            fpsPopup = new PopupWindow(fpsText, ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, false);
            fpsPopup.setTouchable(false);
            fpsPopup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            fpsPopup.showAtLocation(decorView, Gravity.TOP | Gravity.START, dpToPx(16), dpToPx(16));
            fpsLastCount = safePresentCount();
            fpsLastMs = SystemClock.elapsedRealtime();
        }
        fpsHandler.postDelayed(this::tickFps, 500);
    }

    private long safePresentCount() {
        try {
            return nativeGetPresentCount();
        } catch (UnsatisfiedLinkError e) {
            return 0;
        }
    }

    private void tickFps() {
        if (fpsPopup == null || fpsText == null) {
            return;
        }
        long now = SystemClock.elapsedRealtime();
        long c = safePresentCount();
        long dt = Math.max(1, now - fpsLastMs);
        double fps = (c - fpsLastCount) * 1000.0 / dt;
        fpsLastCount = c;
        fpsLastMs = now;
        fpsText.setText(String.format(java.util.Locale.US, "%.1f fps  %.1f ms", fps, fps > 0.5 ? 1000.0 / fps : 0.0));
        fpsHandler.postDelayed(this::tickFps, 500);
    }

    // ---------------------------------------------------------------- game menu (slide-in panel) and exit
    private GameMenu gameMenu;
    private PopupWindow loadingPopup;
    private boolean loadingDone;

    private void setupGameMenu() {
        if (isFinishing() || isDestroyed()) return;
        final View decor = getWindow().getDecorView();
        if (decor.getWindowToken() == null || decor.getWidth() <= 0) {
            decor.postDelayed(this::setupGameMenu, 100);
            return;
        }
        if (gameMenu == null) {
            gameMenu = new GameMenu(this, new GameMenu.Host() {
                @Override public boolean fpsOn() { return fpsOverlayWanted(); }
                @Override public void setFps(boolean on) { setFpsOverlayWanted(on); }
                @Override public boolean hideOverlay() { return hideOverlayButtons(); }
                @Override public void setHideOverlay(boolean hide) { applyHideOverlay(hide); }
                @Override public String touchMode() { return MainActivity.this.touchMode(); }
                @Override public void setTouchMode(String mode) {
                    getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).edit().putString(LauncherActivity.P_TOUCH, mode).apply();
                    updateTouchControls();
                }
                @Override public void recenter() { recenterGyro(); }
                @Override public void shareLog() { shareLogFile(); }
                @Override public void captureEffects() { captureEffectsLog(); }
                @Override public void openLauncherSettings() { confirmLeave(true); }
                @Override public void quitToLauncher() { confirmLeave(false); }
                @Override public void quitGame() { confirmQuit(); }
                @Override public void onMenuClosed() { applyImmersiveMode(); }
            });
        }
        gameMenu.attachStrip();
    }

    /** Back gesture / button: toggles the menu. API 33+ uses the (predictive-back aware) OnBackInvokedCallback, older versions the native key handler / onBackPressed. */
    private void registerBackHandler() {
        if (Build.VERSION.SDK_INT >= 33) {
            try {
                getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                        () -> showGameMenuUi());
            } catch (Throwable t) {
                android.util.Log.w("GravityPort", "back callback: " + t);
            }
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        showGameMenuUi();
    }

    /** Called from native code (any thread) when Back is pressed/held (API < 33). */
    public void showGameMenu() {
        runOnUiThread(this::showGameMenuUi);
    }

    private void showGameMenuUi() {
        if (isFinishing() || isDestroyed()) return;
        if (savePicker != null && savePicker.isOpen()) {   // Back while the slot list is open = cancel / step back
            savePicker.key(SavePicker.CANCEL);
            return;
        }
        if (gameMenu == null) {
            setupGameMenu();
            if (gameMenu == null) return;
        }
        gameMenu.toggle();
    }

    private void applyHideOverlay(boolean hide) {
        getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).edit().putBoolean(LauncherActivity.P_HIDE_OVERLAY, hide).apply();
        if (hide) {
            if (shareOverlayPopup != null) {
                try { shareOverlayPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
                shareOverlayPopup = null;
            }
        } else {
            showOverlayControls();
            if (gameMenu != null) gameMenu.bringToFront();
        }
    }

    private AlertDialog.Builder dialog() {
        return new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert);
    }

    private void confirmQuit() {
        dialog()
                .setTitle(R.string.menu_quit)
                .setMessage(R.string.menu_quit_confirm)
                .setPositiveButton(R.string.menu_quit, (d, w) -> quitGame(false, false))
                .setNegativeButton(R.string.menu_cancel, null)
                .setOnDismissListener(d -> applyImmersiveMode())
                .show();
    }

    /** Quit to the launcher home (or its settings page). The game process is killed (guest threads cannot be unwound). */
    private void confirmLeave(boolean settings) {
        dialog()
                .setTitle(settings ? R.string.menu_settings : R.string.menu_launcher)
                .setMessage(R.string.menu_settings_confirm)
                .setPositiveButton(settings ? R.string.menu_settings : R.string.menu_launcher, (d, w) -> quitGame(true, settings))
                .setNegativeButton(R.string.menu_cancel, null)
                .setOnDismissListener(d -> applyImmersiveMode())
                .show();
    }

    /** Ends the game process (the guest threads cannot be unwound). Optionally returns to the launcher. */
    private void quitGame(boolean toLauncher, boolean settingsPage) {
        try {
            nativeFlushLog();
        } catch (UnsatisfiedLinkError ignored) {
        }
        if (toLauncher) {
            Intent i = new Intent(this, LauncherActivity.class);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            i.putExtra(LauncherActivity.EXTRA_SHOW_SETTINGS, true);
            if (settingsPage) i.putExtra(LauncherActivity.EXTRA_SCREEN, "settings");
            startActivity(i);
        } else {
            finishAndRemoveTask();
        }
        new Handler(Looper.getMainLooper()).postDelayed(() -> Process.killProcess(Process.myPid()), 350);
    }

    // ---------------------------------------------------------------- start-up overlay (covers the black boot period until the first frame is presented)
    private void showLoadingOverlay() {
        if (loadingDone) return;
        final View decor = getWindow().getDecorView();
        decor.post(new Runnable() {
            @Override public void run() {
                if (loadingDone || isFinishing() || isDestroyed() || loadingPopup != null) return;
                if (decor.getWindowToken() == null || decor.getWidth() <= 0) {
                    decor.postDelayed(this, 100);
                    return;
                }
                FrameLayout f = new FrameLayout(MainActivity.this);
                f.setBackground(new Ui.Bg());
                LinearLayout col = new LinearLayout(MainActivity.this);
                col.setOrientation(LinearLayout.VERTICAL);
                col.setGravity(Gravity.CENTER_HORIZONTAL);
                col.addView(Ui.logo(MainActivity.this, 96, false));
                File ext = getExternalFilesDir(null);
                boolean cached = ext != null && new File(ext, "pipeline_cache.bin").length() > 4096;
                TextView t = Ui.caps(MainActivity.this, cached ? "Starting game" : "Building shader cache", 13, Ui.DIM2);
                t.setPadding(dpToPx(2), dpToPx(22), 0, 0);
                col.addView(t);
                Ui.Bar bar = new Ui.Bar(MainActivity.this);
                bar.indeterminate = true;
                LinearLayout.LayoutParams bl = new LinearLayout.LayoutParams(dpToPx(200), dpToPx(2));
                bl.topMargin = dpToPx(18);
                col.addView(bar, bl);
                f.addView(col, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
                PopupWindow p = new PopupWindow(f, decor.getWidth(), decor.getHeight(), false);
                p.setTouchable(false);
                p.setClippingEnabled(false);
                p.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
                try {
                    p.showAtLocation(decor, Gravity.TOP | Gravity.START, 0, 0);
                } catch (RuntimeException e) {
                    return;
                }
                loadingPopup = p;
                final long t0 = SystemClock.elapsedRealtime();
                final long base = safePresentCount();
                loadHandler.postDelayed(new Runnable() {
                    @Override public void run() {
                        if (loadingPopup == null) return;
                        boolean first = safePresentCount() > base + 2;
                        if (first || SystemClock.elapsedRealtime() - t0 > 120000) {
                            loadingDone = true;
                            try { loadingPopup.dismiss(); } catch (RuntimeException ignored) { }
                            loadingPopup = null;
                            return;
                        }
                        loadHandler.postDelayed(this, 250);
                    }
                }, 250);
            }
        });
    }

    private final Handler loadHandler = new Handler(Looper.getMainLooper());

    private int dpToPx(int dp) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, dp, getResources().getDisplayMetrics()));
    }
}
