package com.gravityport.app;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.util.List;
import java.util.Locale;

/**
 * Launcher: Home (save card, Continue / New game / Settings), save list, Settings (Performance / Display / Controls / Data /
 * About), game import and the loading screen ("Preparing shaders" with real progress, then the game starts).
 * Portrait and landscape are both supported (the activity handles the configuration change itself and rebuilds the screen);
 * the game activities keep their own forced landscape.
 *
 * Settings live in SharedPreferences and are written to <files>/gr_settings.txt (KEY=VALUE, read by the native layer at
 * start-up; gr_env.txt still wins). Play starts Game30Activity / Game60Activity / Game120Activity (":game" process).
 */
public class LauncherActivity extends Activity {
    static final String PREFS = "gr_settings";
    static final String P_FPS = "fps_overlay";
    static final String P_RATE = "framerate";
    static final String P_SCALE = "scale";
    static final String P_STICK = "stick_x100";
    static final String P_PS4 = "ps4_controls";
    static final String P_PERF = "verbose_perf";
    static final String P_WIDE = "widescreen";            // legacy toggle (false -> 16:9)
    static final String P_ASPECT = "aspect";               // "native" | "16:9" | "21:9" | "4:3" | "custom"
    static final String P_ASPECT_CUSTOM = "aspect_custom"; // number (w/h) or "w:h" for the custom option
    static final String P_SKIP = "skip_launcher";
    static final String P_TOUCH = "touch_controls";        // "auto" | "on" | "off"
    static final String P_HIDE_OVERLAY = "hide_overlay";   // hide the Share Log / Recenter buttons
    static final String P_TILT = "slide_tilt_deg";         // gravity slide: roll (degrees) injected at full left-stick while L2+R2 are held
    static final String P_STEER = "slide_steer_pct";       // gravity slide stick steering: finger travel, % of panel width (0 = off)
    // "Graphics debug" A/B toggles: each ON writes the matching GXM_* env line into gr_settings.txt (see GFX_DEBUG)
    static final String[][] GFX_DEBUG = {
        {"gfx_fbf_flag_all_off", "Ordering flag only on fetch pipelines", "GXM_FBF_FLAG_ALL=0 (pre wave-11 behaviour)"},
        {"gfx_depth_store2", "Always store depth", "GXM_DEPTH_STORE=2"},
        {"gfx_depth_copy", "Copy depth for sampling", "GXM_DEPTH_COPY=1 (no direct depth sampling)"},
        {"gfx_roa_ds_off", "No ordered depth/stencil access", "GXM_ROA_DS=0 (disable the wave-13 veiling fix)"},
        {"gfx_expo_wb_off", "Exposure writeback off", "GXM_EXPOSURE_WB=0"},
        {"gfx_no_ub_extent", "Full uniform buffer copies", "GXM_NO_UB_EXTENT=1"},
        {"gfx_vis_force", "Force all objects visible", "GXM_VIS_FORCE=1 (pop-in test)"},
        {"gfx_capture", "Effects capture (draw ring)", "GXM_DRAWRING=1 (enables the in-game menu item Capture effects log)"},
    };
    // "Effects mode" (single choice, 0.17.0): index into FX_NAMES; replaces the 0.16 toggles gfx_fbfetch_a / gfx_fbf_barrier_off (ignored now)
    static final String P_FX = "effects_mode_v17";
    static final String[] FX_NAMES = {"Default", "Split passes", "Split + path B", "0.16 barrier"};
    static final String[][] FX_ENV = {{}, {"GXM_FBF_SPLIT=1"}, {"GXM_FBF_SPLIT=1", "GXM_FBFETCH=B"}, {"GXM_FBF_BARRIER=1"}};
    static final String P_SLOT = "load_slot";              // save slot Continue loads (-1 = newest)
    static final String EXTRA_SHOW_SETTINGS = "show_settings";   // do not auto-skip the launcher (set by the in-game menu)
    static final String EXTRA_SCREEN = "screen";                 // "settings" opens the settings page directly

    private static final float[] SCALES = {0.75f, 1.0f, 1.5f, 2.0f, 3.0f};
    private static final String[] SCALE_NAMES = {"0.75×", "1×", "1.5×", "2×", "3×"};
    private static final int[] RATES = {30, 60, 120};

    private static final int S_HOME = 0, S_SAVES = 1, S_SETTINGS = 2, S_IMPORT = 3, S_PROGRESS = 4, S_LOADING = 5;

    private SharedPreferences prefs;
    private FrameLayout root;
    private Runnable screenBuilder;
    private int screen = S_HOME;
    private String filesDir;
    private final Handler ui = new Handler(Looper.getMainLooper());

    @Override
    protected void onCreate(Bundle b) {
        CrashDiag.onAppStart(this);
        CrashDiag.installHandler(this, null);
        super.onCreate(b);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        File ext = getExternalFilesDir(null);
        filesDir = ext != null ? ext.getAbsolutePath() : getFilesDir().getAbsolutePath();
        getWindow().setStatusBarColor(Ui.BG);
        getWindow().setNavigationBarColor(Ui.BG);
        root = new FrameLayout(this);
        root.setBackground(new Ui.Bg());
        root.setOnApplyWindowInsetsListener((v, ins) -> {
            int l, t, r, bt;
            if (Build.VERSION.SDK_INT >= 30) {
                android.graphics.Insets i = ins.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                l = i.left; t = i.top; r = i.right; bt = i.bottom;
            } else {
                l = ins.getSystemWindowInsetLeft(); t = ins.getSystemWindowInsetTop(); r = ins.getSystemWindowInsetRight(); bt = ins.getSystemWindowInsetBottom();
            }
            v.setPadding(l, t, r, bt);
            return ins;
        });
        setContentView(root);
        registerBackCallback();

        Intent in = getIntent();
        boolean forceShow = in != null && in.getBooleanExtra(EXTRA_SHOW_SETTINGS, false);
        boolean openSettings = in != null && "settings".equals(in.getStringExtra(EXTRA_SCREEN));
        if (!GameImporter.isComplete(filesDir)) {
            show(S_IMPORT, this::buildImportUi);
            return;
        }
        if (prefs.getBoolean(P_SKIP, false) && !forceShow) {
            launch(false);
            return;
        }
        if (openSettings) show(S_SETTINGS, this::buildSettings);
        else show(S_HOME, this::buildHome);
    }

    @Override
    public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        if (screenBuilder != null && screen != S_LOADING) screenBuilder.run();   // re-layout for the new orientation
    }

    private void show(int id, Runnable builder) {
        screen = id;
        screenBuilder = builder;
        builder.run();
    }

    private void setScreen(View v) {
        root.removeAllViews();
        root.addView(v, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    // ------------------------------------------------------------------ layout helpers
    private int dp(float v) {
        return Ui.dp(this, v);
    }

    private boolean landscape() {
        return getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE;
    }

    private int screenWidthDp() {
        return Math.round(getResources().getConfiguration().screenWidthDp);
    }

    private AlertDialog.Builder dialog() {
        return new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert);
    }

    /** vertical scroll page; content column is centred and at most maxDp wide */
    private LinearLayout page(ScrollView[] outScroll, int maxDp) {
        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(true);
        sv.setVerticalScrollBarEnabled(false);
        FrameLayout holder = new FrameLayout(this);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(28), dp(28), dp(28), dp(28));
        int capPx = dp(maxDp + 56);
        int w = getResources().getDisplayMetrics().widthPixels > capPx + dp(16) ? capPx : ViewGroup.LayoutParams.MATCH_PARENT;
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(w, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER_HORIZONTAL);
        holder.addView(col, lp);
        sv.addView(holder, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        outScroll[0] = sv;
        return col;
    }

    private String versionName() {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "";
        }
    }

    // ------------------------------------------------------------------ HOME
    private void buildHome() {
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        List<SaveSlots.Slot> slots = SaveSlots.list(filesDir);
        SaveSlots.Slot chosen = chosenSlot(slots);

        boolean land = landscape() && screenWidthDp() >= 560;
        FrameLayout wrap = new FrameLayout(this);

        LinearLayout brand = new LinearLayout(this);
        brand.setOrientation(LinearLayout.VERTICAL);
        brand.setGravity(Gravity.CENTER);
        brand.addView(Ui.logo(this, land ? 120 : 132, false));
        TextView title = Ui.title(this, "Gravity Rush", land ? 26 : 28);
        title.setPadding(dp(10), dp(20), 0, 0);
        title.setGravity(Gravity.CENTER);
        brand.addView(title);
        TextView tag = Ui.caps(this, "Native port", 12, Ui.TEAL);
        tag.setPadding(dp(2), dp(10), 0, 0);
        brand.addView(tag, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        tag.setGravity(Gravity.CENTER);

        LinearLayout menu = new LinearLayout(this);
        menu.setOrientation(LinearLayout.VERTICAL);
        menu.addView(saveCard(chosen), Ui.fullWidth(this, 0));
        boolean any = !slots.isEmpty();
        if (any) {
            menu.addView(Ui.button(this, "Continue", true, () -> launch(false)), Ui.fullWidth(this, 16));
        }
        menu.addView(Ui.button(this, "New game", !any, () -> launch(true)), Ui.fullWidth(this, any ? 10 : 16));
        menu.addView(Ui.button(this, "Settings", false, () -> show(S_SETTINGS, this::buildSettings)), Ui.fullWidth(this, 10));
        TextView cap = Ui.caps(this, "Native build · Vulkan", 11, Ui.DIM);
        cap.setGravity(Gravity.CENTER);
        menu.addView(cap, Ui.fullWidth(this, 22));

        TextView ver = Ui.caps(this, "Android port · v" + versionName(), 11, Ui.DIM);

        if (land) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(32), dp(16), dp(32), dp(16));
            row.addView(brand, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f));
            ScrollView[] sv = new ScrollView[1];
            ScrollView s = new ScrollView(this);
            s.setFillViewport(true);
            s.setVerticalScrollBarEnabled(false);
            LinearLayout c = new LinearLayout(this);
            c.setOrientation(LinearLayout.VERTICAL);
            c.setGravity(Gravity.CENTER_VERTICAL);
            c.setPadding(dp(16), dp(8), dp(16), dp(8));
            c.addView(menu, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            s.addView(c, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            row.addView(s, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f));
            wrap.addView(row);
        } else {
            ScrollView[] sv = new ScrollView[1];
            LinearLayout col = page(sv, 460);
            col.addView(ver, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            ((LinearLayout.LayoutParams) ver.getLayoutParams()).gravity = Gravity.END;
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
            col.addView(brand, blp);
            col.addView(menu, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            wrap.addView(sv[0]);
        }
        if (land) {
            FrameLayout.LayoutParams vl = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
            vl.setMargins(0, dp(14), dp(24), 0);
            wrap.addView(ver, vl);
        }
        setScreen(wrap);
    }

    /** the slot Continue will load: the picked one if it still exists, else the newest */
    private SaveSlots.Slot chosenSlot(List<SaveSlots.Slot> slots) {
        int want = prefs.getInt(P_SLOT, -1);
        for (SaveSlots.Slot s : slots) if (s.id == want) return s;
        return slots.isEmpty() ? null : slots.get(0);
    }

    private View saveCard(SaveSlots.Slot s) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.HORIZONTAL);
        card.setGravity(Gravity.CENTER_VERTICAL);
        card.setPadding(dp(10), dp(10), dp(14), dp(10));
        card.setBackground(Ui.cardBg(this, true));
        card.setClickable(true);
        card.setOnClickListener(v -> {
            if (s != null) show(S_SAVES, this::buildSaveList);
        });
        card.addView(thumb(), new LinearLayout.LayoutParams(dp(84), dp(56)));
        LinearLayout tx = new LinearLayout(this);
        tx.setOrientation(LinearLayout.VERTICAL);
        tx.setPadding(dp(14), 0, dp(8), 0);
        if (s == null) {
            tx.addView(Ui.text(this, "No save yet", 18, Ui.TEXT, true, 0.02f));
            TextView h = Ui.text(this, "Start a new game to create one", 12, Ui.DIM2, false, 0.02f);
            h.setPadding(0, dp(3), 0, 0);
            tx.addView(h);
        } else {
            tx.addView(Ui.text(this, s.name(), 18, Ui.TEXT, true, 0.02f));
            TextView d = Ui.text(this, s.date(), 12, Ui.DIM2, false, 0.02f);
            d.setPadding(0, dp(3), 0, 0);
            tx.addView(d);
            TextView e = Ui.text(this, s.episode, 12, Ui.DIM2, false, 0.02f);
            e.setMaxLines(2);
            e.setEllipsize(android.text.TextUtils.TruncateAt.END);
            tx.addView(e);
        }
        card.addView(tx, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        if (s != null) card.addView(Ui.chevron(this));
        return card;
    }

    private View thumb() {
        FrameLayout f = new FrameLayout(this);
        GradientDrawable g = new GradientDrawable(GradientDrawable.Orientation.TL_BR, new int[] {0xFF3E5A2C, 0xFF16241B});
        g.setCornerRadius(dp(2));
        f.setBackground(g);
        android.widget.ImageView lg = new android.widget.ImageView(this);
        lg.setImageResource(R.drawable.logo_cat);
        lg.setAlpha(0.55f);
        f.addView(lg, new FrameLayout.LayoutParams(dp(34), dp(34), Gravity.CENTER));
        return f;
    }

    // ------------------------------------------------------------------ SAVE LIST
    private void buildSaveList() {
        List<SaveSlots.Slot> slots = SaveSlots.list(filesDir);
        SaveSlots.Slot chosen = chosenSlot(slots);
        boolean pinned = prefs.getInt(P_SLOT, -1) >= 0;
        ScrollView[] sv = new ScrollView[1];
        LinearLayout col = page(sv, 560);
        col.addView(header("Saves"));
        TextView h = Ui.hint(this, "Pick the save that Continue loads. By default the newest save is used.");
        h.setPadding(0, dp(14), 0, dp(14));
        col.addView(h);
        col.addView(slotRow(null, !pinned));
        for (SaveSlots.Slot s : slots) col.addView(slotRow(s, pinned && chosen != null && chosen.id == s.id));
        col.addView(Ui.vspace(this, 20));
        col.addView(Ui.button(this, "Back", true, () -> show(S_HOME, this::buildHome)), Ui.fullWidth(this, 0));
        setScreen(sv[0]);
    }

    private View slotRow(SaveSlots.Slot s, boolean selected) {
        LinearLayout r = new LinearLayout(this);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(dp(10), dp(10), dp(14), dp(10));
        r.setBackground(Ui.cardBg(this, selected));
        r.setClickable(true);
        LinearLayout.LayoutParams lp = Ui.fullWidth(this, 10);
        if (s == null) {
            LinearLayout tx = new LinearLayout(this);
            tx.setOrientation(LinearLayout.VERTICAL);
            tx.setPadding(dp(8), dp(6), 0, dp(6));
            tx.addView(Ui.text(this, "NEWEST SAVE", 13, Ui.TEXT, true, 0.16f));
            TextView d = Ui.text(this, "Continue always loads the most recent slot", 12, Ui.DIM2, false, 0.02f);
            d.setPadding(0, dp(4), 0, 0);
            tx.addView(d);
            r.addView(tx, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            r.setOnClickListener(v -> {
                prefs.edit().putInt(P_SLOT, -1).apply();
                show(S_HOME, this::buildHome);
            });
        } else {
            r.addView(thumb(), new LinearLayout.LayoutParams(dp(84), dp(56)));
            LinearLayout tx = new LinearLayout(this);
            tx.setOrientation(LinearLayout.VERTICAL);
            tx.setPadding(dp(14), 0, dp(8), 0);
            tx.addView(Ui.text(this, s.name() + "  ·  slot " + s.id, 16, Ui.TEXT, true, 0.02f));
            TextView d = Ui.text(this, s.date(), 12, Ui.DIM2, false, 0.02f);
            d.setPadding(0, dp(3), 0, 0);
            tx.addView(d);
            TextView e = Ui.text(this, s.episode, 12, Ui.DIM2, false, 0.02f);
            e.setMaxLines(2);
            e.setEllipsize(android.text.TextUtils.TruncateAt.END);
            tx.addView(e);
            if (!s.detail.isEmpty()) {
                TextView dt = Ui.text(this, s.detail.replace("\n", "  ·  "), 11, Ui.DIM, false, 0.02f);
                dt.setMaxLines(2);
                dt.setEllipsize(android.text.TextUtils.TruncateAt.END);
                dt.setPadding(0, dp(3), 0, 0);
                tx.addView(dt);
            }
            r.addView(tx, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            r.setOnClickListener(v -> {
                prefs.edit().putInt(P_SLOT, s.id).apply();
                show(S_HOME, this::buildHome);
            });
        }
        if (selected) r.addView(Ui.chevron(this));
        r.setLayoutParams(lp);
        return r;
    }

    private View header(String name) {
        LinearLayout h = new LinearLayout(this);
        h.setGravity(Gravity.CENTER_VERTICAL);
        h.addView(Ui.logo(this, 36, false));
        TextView t = Ui.title(this, name, 22);
        t.setPadding(dp(14), 0, 0, 0);
        h.addView(t);
        return h;
    }

    // ------------------------------------------------------------------ SETTINGS
    private void buildSettings() {
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        boolean two = landscape() && screenWidthDp() >= 700;
        ScrollView[] sv = new ScrollView[1];
        LinearLayout col = page(sv, two ? 1040 : 560);
        col.addView(header("Settings"));
        TextView note = Ui.hint(this, "Settings take effect the next time the game starts.");
        note.setPadding(0, dp(10), 0, 0);
        col.addView(note);

        LinearLayout a, b;
        if (two) {
            LinearLayout cols = new LinearLayout(this);
            cols.setOrientation(LinearLayout.HORIZONTAL);
            a = new LinearLayout(this);
            a.setOrientation(LinearLayout.VERTICAL);
            b = new LinearLayout(this);
            b.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams la = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            la.rightMargin = dp(20);
            LinearLayout.LayoutParams lb = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            lb.leftMargin = dp(20);
            cols.addView(a, la);
            cols.addView(b, lb);
            col.addView(cols);
        } else {
            a = col;
            b = col;
        }

        // --- PERFORMANCE
        a.addView(Ui.section(this, "Performance"));
        int rate = prefs.getInt(P_RATE, 30);
        a.addView(Ui.segmentedRow(this, "Frame rate", "60 and 120 use patched game code. 120 is experimental and needs a 120 Hz display.",
                new String[] {"30", "60", "120"}, rate == 120 ? 2 : rate == 60 ? 1 : 0,
                i -> prefs.edit().putInt(P_RATE, RATES[i]).apply()));
        float sc = prefs.getFloat(P_SCALE, 2.0f);
        int si = 3;
        for (int i = 0; i < SCALES.length; i++) if (Math.abs(SCALES[i] - sc) < 0.01f) si = i;
        a.addView(Ui.segmentedRow(this, "Resolution", "Internal render scale. 1× = 960×544 (Vita), 2× = 1920×1088.", SCALE_NAMES, si,
                i -> prefs.edit().putFloat(P_SCALE, SCALES[i]).apply()));
        a.addView(toggle("FPS overlay", null, P_FPS, false));
        a.addView(toggle("Verbose performance log", "GPU profile, bigger log file", P_PERF, false));

        // --- DISPLAY
        a.addView(Ui.section(this, "Display"));
        addAspectSettings(a);
        a.addView(toggle("Hide overlay buttons", "Share Log and Recenter stay in the in-game menu", P_HIDE_OVERLAY, false));

        // --- GRAPHICS DEBUG
        a.addView(Ui.section(this, "Graphics debug"));
        int fxi = Math.max(0, Math.min(FX_NAMES.length - 1, prefs.getInt(P_FX, 0)));
        a.addView(Ui.segmentedRow(this, "Effects mode",
                "Default: path A, no barrier. Split passes (try for veiling): GXM_FBF_SPLIT=1. Split + path B: also GXM_FBFETCH=B. 0.16 barrier mode (reference): GXM_FBF_BARRIER=1.",
                FX_NAMES, fxi, i -> prefs.edit().putInt(P_FX, i).apply()));
        for (String[] g : GFX_DEBUG) a.addView(toggle(g[1], g[2], g[0], false));

        // --- CONTROLS
        b.addView(Ui.section(this, "Controls"));
        b.addView(toggle("PS4-style triggers", "L2 + R2 = Gravity Slide, R2 = dodge swipe (no touch needed)", P_PS4, true));
        String tcv = prefs.getString(P_TOUCH, "auto");
        b.addView(Ui.segmentedRow(this, "On-screen touch controls", "Auto shows them while no gamepad is connected",
                new String[] {"Auto", "On", "Off"}, tcv.equals("on") ? 1 : tcv.equals("off") ? 2 : 0,
                i -> prefs.edit().putString(P_TOUCH, i == 1 ? "on" : i == 2 ? "off" : "auto").apply()));
        b.addView(Ui.sliderRow(this, "Left stick multiplier", null, 100, Math.max(0, Math.min(100, prefs.getInt(P_STICK, 140) - 100)),
                p -> prefs.edit().putInt(P_STICK, 100 + p).apply(), p -> String.format(Locale.US, "%.2f×", p / 100f + 1f)));
        b.addView(Ui.sliderRow(this, "Gravity Slide tilt", "Roll injected at full left stick while sliding (like tilting the console)", 70,
                Math.max(0, Math.min(70, prefs.getInt(P_TILT, 35))), p -> prefs.edit().putInt(P_TILT, p).apply(),
                p -> p == 0 ? "OFF" : p + "°"));
        b.addView(Ui.sliderRow(this, "Gravity Slide finger steering", "Alternative to tilt: the slide fingers move with the stick", 60,
                Math.max(0, Math.min(60, prefs.getInt(P_STEER, 0))), p -> prefs.edit().putInt(P_STEER, p).apply(),
                p -> p == 0 ? "OFF" : p + "%"));

        // --- DATA
        b.addView(Ui.section(this, "Data"));
        b.addView(Ui.actionRow(this, "Import game (.pkg)", "Install or re-install Gravity Rush from your own PS Vita package. Saves are kept.",
                () -> show(S_IMPORT, this::buildImportUi)));
        b.addView(Ui.actionRow(this, "Import save", "From a Vita / Vita3K savedata folder or a .zip. Your current save is backed up first.", this::importSaveDialog));
        b.addView(Ui.actionRow(this, "Export save (.zip)", "Send your save to someone, or back it up", this::exportSave));
        b.addView(Ui.actionRow(this, "Delete game data", "Removes the imported game files, saves are kept", this::confirmDelete));

        // --- LOGS
        b.addView(Ui.section(this, "Logs"));
        b.addView(Ui.actionRow(this, "Share log", "The log of the current / last run.", () -> shareLogs(false)));
        b.addView(Ui.actionRow(this, "Share previous log", "The run before the last one (use this after a crash and relaunch).", () -> shareLogs(true)));

        // --- ABOUT
        b.addView(Ui.section(this, "About"));
        b.addView(toggle("Skip the launcher", "Start the game right away. In game: Back, then Quit to launcher.", P_SKIP, false));
        LinearLayout about = new LinearLayout(this);
        about.setOrientation(LinearLayout.VERTICAL);
        about.setPadding(0, dp(12), 0, 0);
        about.addView(Ui.body(this, "Gravity Rush · Native port"));
        TextView ab = Ui.hint(this, "Version " + versionName() + "  ·  Native build, Vulkan\n"
                + "In game: Back (or swipe in from the left edge) opens the menu. L1 / R1 = Vita L / R (R1 = float).");
        ab.setPadding(0, dp(4), 0, 0);
        about.addView(ab);
        b.addView(about);

        col.addView(Ui.vspace(this, 24));
        col.addView(Ui.button(this, "Back", true, () -> show(S_HOME, this::buildHome)), Ui.fullWidth(this, 0));
        setScreen(sv[0]);
    }

    /** Share gravityport[_prev].log and runtime[_prev].log (whichever exist) as multiple attachments via the FileProvider. */
    private void shareLogs(boolean prev) {
        File dir = getExternalFilesDir(null);
        String sfx = prev ? "_prev.log" : ".log";
        java.util.ArrayList<Uri> uris = new java.util.ArrayList<>();
        StringBuilder note = new StringBuilder(prev ? "Gravity Rush previous-run log" : "Gravity Rush log");
        java.text.SimpleDateFormat df = new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US);
        if (dir != null) {
            for (String base : new String[] {"gravityport", "runtime"}) {
                File f = new File(dir, base + sfx);
                if (!f.exists() || f.length() == 0) continue;
                try {
                    uris.add(androidx.core.content.FileProvider.getUriForFile(this, getPackageName() + ".fileprovider", f));
                    note.append("\n").append(f.getName()).append(" last modified ").append(df.format(new java.util.Date(f.lastModified())))
                            .append(" (").append(f.length() / 1024).append(" KB)");
                } catch (IllegalArgumentException ignored) { }
            }
        }
        if (uris.isEmpty()) {
            Toast.makeText(this, prev ? "No previous log yet" : "No log yet", Toast.LENGTH_SHORT).show();
            return;
        }
        Intent send = new Intent(Intent.ACTION_SEND_MULTIPLE);
        send.setType("text/plain");
        send.putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris);
        send.putExtra(Intent.EXTRA_SUBJECT, prev ? "Gravity Rush previous log" : "Gravity Rush log");
        send.putExtra(Intent.EXTRA_TEXT, note.toString());
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            startActivity(Intent.createChooser(send, prev ? "Share previous log" : "Share log"));
        } catch (android.content.ActivityNotFoundException e) {
            Toast.makeText(this, "Unable to share log: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private View toggle(String label, String desc, String key, boolean def) {
        return Ui.toggleRow(this, label, desc, prefs.getBoolean(key, def), on -> prefs.edit().putBoolean(key, on).apply());
    }

    private void confirmDelete() {
        dialog().setTitle("Delete game data?")
                .setMessage("Removes the imported game files. Your save data stays. You will need the .pkg and license again to play.")
                .setPositiveButton("Delete", (d, w) -> new Thread(() -> {
                    GameImporter.deleteGame(filesDir);
                    runOnUiThread(() -> show(S_IMPORT, this::buildImportUi));
                }).start())
                .setNegativeButton("Cancel", null).show();
    }

    private void importSaveDialog() {
        dialog().setTitle("Import save")
                .setMessage("Pick the savedata folder (with data0000.bin and sce_sys) or a .zip containing it.")
                .setPositiveButton("Folder", (d, w) -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_SAVE_TREE))
                .setNeutralButton("Zip file", (d, w) -> {
                    Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                    i.addCategory(Intent.CATEGORY_OPENABLE);
                    i.setType("*/*");
                    startActivityForResult(i, REQ_SAVE_ZIP);
                })
                .setNegativeButton("Cancel", null).show();
    }

    private void exportSave() {
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/zip");
        i.putExtra(Intent.EXTRA_TITLE, "gravity_rush_save.zip");
        startActivityForResult(i, REQ_SAVE_OUT);
    }

    // ------------------------------------------------------------------ aspect ratio (3D view; HUD and menus stay 16:9, scaled to fit when narrower)
    private static final String[] ASPECT_KEYS = {"native", "16:9", "21:9", "4:3", "custom"};
    private static final String[] ASPECT_NAMES = {"Native", "16:9", "21:9", "4:3", "Custom"};

    private String aspectKey() {
        String k = prefs.getString(P_ASPECT, null);
        if (k == null) {
            k = prefs.getBoolean(P_WIDE, true) ? "native" : "16:9";   // migrate the old widescreen toggle
        }
        return k;
    }

    /** Value for GR_ASPECT: "" = native. */
    private String aspectValue() {
        String k = aspectKey();
        switch (k) {
            case "16:9": return "1.7778";
            case "21:9": return "2.3333";
            case "4:3": return "1.3333";
            case "custom": {
                String c = prefs.getString(P_ASPECT_CUSTOM, "").trim();
                try {
                    double v = c.contains(":") ? Double.parseDouble(c.substring(0, c.indexOf(':')).trim()) / Double.parseDouble(c.substring(c.indexOf(':') + 1).trim()) : Double.parseDouble(c);
                    if (v >= 1.0 && v <= 3.0) {
                        return String.format(Locale.US, "%.4f", v);
                    }
                } catch (RuntimeException ignored) {
                }
                return "";
            }
            default: return "";
        }
    }

    private void addAspectSettings(LinearLayout col) {
        String cur = aspectKey();
        int ci = 0;
        for (int i = 0; i < ASPECT_KEYS.length; i++) if (ASPECT_KEYS[i].equals(cur)) ci = i;
        final EditText custom = Ui.edit(this, "1.0 - 3.0 (e.g. 2.1667) or 21:9", prefs.getString(P_ASPECT_CUSTOM, ""));
        custom.setVisibility(cur.equals("custom") ? View.VISIBLE : View.GONE);
        custom.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence a, int b, int c, int d) { }
            @Override public void onTextChanged(CharSequence a, int b, int c, int d) { }
            @Override public void afterTextChanged(android.text.Editable e) {
                prefs.edit().putString(P_ASPECT_CUSTOM, e.toString()).apply();
            }
        });
        col.addView(Ui.segmentedRow(this, "Aspect ratio",
                "Native fills the whole screen. 16:9 is the Vita original (bars on wider screens). The HUD stays 16:9 and scales to fit when narrower.",
                ASPECT_NAMES, ci, i -> {
                    prefs.edit().putString(P_ASPECT, ASPECT_KEYS[i]).apply();
                    custom.setVisibility(ASPECT_KEYS[i].equals("custom") ? View.VISIBLE : View.GONE);
                }));
        LinearLayout.LayoutParams lp = Ui.fullWidth(this, 4);
        lp.bottomMargin = dp(8);
        col.addView(custom, lp);
    }

    // ------------------------------------------------------------------ settings file + launching
    private void writeSettingsFile(boolean newGame) {
        File dir = getExternalFilesDir(null);
        if (dir == null) {
            return;
        }
        StringBuilder sb = new StringBuilder("# written by the launcher settings screen; gr_env.txt overrides these\n");
        sb.append(String.format(Locale.US, "GR_SCALE=%.2f\n", prefs.getFloat(P_SCALE, 2.0f)));
        sb.append(String.format(Locale.US, "GR_STICK_MULT=%.2f\n", prefs.getInt(P_STICK, 140) / 100f));
        sb.append(String.format(Locale.US, "GR_SLIDE_STEER=%.2f\n", prefs.getInt(P_STEER, 0) / 100f));
        sb.append(String.format(Locale.US, "GR_SLIDE_TILT_DEG=%d\n", prefs.getInt(P_TILT, 35)));
        sb.append("GR_PS4_CONTROLS=").append(prefs.getBoolean(P_PS4, true) ? 1 : 0).append('\n');
        String asp = aspectValue();   // "" = native (fill the screen)
        sb.append("GR_WIDESCREEN=1\n");
        if (!asp.isEmpty()) {
            sb.append("GR_ASPECT=").append(asp).append('\n');
        }
        sb.append("GR_FRAMERATE=").append(prefs.getInt(P_RATE, 30)).append('\n');
        if (prefs.getBoolean(P_PERF, false)) {
            sb.append("GXM_PROFILE=1\n");
        }
        int fxm = Math.max(0, Math.min(FX_ENV.length - 1, prefs.getInt(P_FX, 0)));
        for (String e : FX_ENV[fxm]) sb.append(e).append((char) 10);
        for (String[] g : GFX_DEBUG) {
            if (!prefs.getBoolean(g[0], false)) continue;
            String line = g[2].substring(0, g[2].indexOf(' ') < 0 ? g[2].length() : g[2].indexOf(' '));   // KEY=VALUE up to the first space
            sb.append(line).append((char) 10);
        }
        if (prefs.getBoolean("gfx_capture", false)) sb.append("GXM_CAPTURE_DIR=").append(dir.getAbsolutePath()).append((char) 10);
        int slot = prefs.getInt(P_SLOT, -1);
        if (!newGame && slot >= 0) {
            sb.append("GR_LOAD_SLOT=").append(slot).append('\n');   // runtime/core/stubs.c: the save dialog's LOAD picks this slot
        }
        try (FileWriter w = new FileWriter(new File(dir, "gr_settings.txt"))) {
            w.write(sb.toString());
        } catch (IOException ignored) {
        }
    }

    /**
     * Writes the settings, shows the loading screen (shader extraction with real progress when the APK changed) and starts the game.
     * New game: the runtime has no "start a new game" entry point, so this launches the game without GR_LOAD_SLOT and the game's
     * own title menu is used (pick New Game there); Continue loads the newest save or the slot picked in the save list.
     */
    private void launch(boolean newGame) {
        writeSettingsFile(newGame);
        show(S_LOADING, () -> buildLoading(newGame));
    }

    private void buildLoading(boolean newGame) {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        FrameLayout f = new FrameLayout(this);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.addView(Ui.logo(this, 120, false));
        final boolean needShaders = !ShaderStore.upToDate(this);
        final TextView label = Ui.caps(this, needShaders ? "Preparing shaders" : "Launching", 13, Ui.DIM2);
        label.setPadding(dp(2), dp(26), 0, 0);
        col.addView(label);
        final Ui.Bar bar = new Ui.Bar(this);
        LinearLayout.LayoutParams bl = new LinearLayout.LayoutParams(dp(200), dp(2));
        bl.topMargin = dp(22);
        col.addView(bar, bl);
        final TextView pct = Ui.caps(this, needShaders ? "0%" : "", 11, Ui.DIM);
        pct.setPadding(0, dp(12), 0, 0);
        col.addView(pct);
        f.addView(col, Ui.center(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setScreen(f);
        if (!needShaders) {
            bar.indeterminate = true;
            bar.invalidate();
        }
        new Thread(() -> {
            if (needShaders) {
                ShaderStore.ensure(this, (done, total) -> ui.post(() -> {
                    int v = total > 0 ? done * 1000 / total : 0;
                    bar.set(v);
                    pct.setText((v / 10) + "%");
                }));
            }
            ui.post(() -> {
                label.setText("LAUNCHING");
                pct.setText("");
                bar.indeterminate = true;
                bar.invalidate();
            });
            try {
                Thread.sleep(needShaders ? 400 : 700);
            } catch (InterruptedException ignored) {
            }
            ui.post(this::startGame);
        }, "gr-prep").start();
    }

    private void startGame() {
        int rate = prefs.getInt(P_RATE, 30);
        Class<?> cls = rate == 120 ? Game120Activity.class : rate == 60 ? Game60Activity.class : Game30Activity.class;
        Intent i = new Intent(this, cls);
        i.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP);
        startActivity(i);
        finish();
    }

    // ------------------------------------------------------------------ game import (PKG + license picked via SAF)
    private static final int REQ_PKG = 71, REQ_LIC = 72, REQ_SAVE_TREE = 73, REQ_SAVE_ZIP = 74, REQ_SAVE_OUT = 75;
    private Uri pkgUri;
    private byte[] licenseBytes;
    private String licenseName;
    private EditText zrifField;
    private TextView pkgLabel, licLabel;
    private volatile boolean importing;
    private volatile boolean cancelFlag;

    private void buildImportUi() {
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        String keepZrif = zrifField != null ? zrifField.getText().toString() : "";
        ScrollView[] sv = new ScrollView[1];
        LinearLayout col = page(sv, 560);
        col.addView(header("Install game"));
        TextView sub = Ui.hint(this, "Install the game from your own PS Vita package. Step 1: pick the .pkg file. Step 2: give the license "
                + "(zRIF text or work.bin / .rif file). The game is decrypted into the app's private storage; afterwards you can delete the .pkg.");
        sub.setPadding(0, dp(14), 0, dp(14));
        col.addView(sub);

        col.addView(Ui.button(this, "1. Import game (.pkg)", false, () -> openPicker(REQ_PKG)), Ui.fullWidth(this, 6));
        pkgLabel = Ui.hint(this, pkgUri == null ? "No file selected" : "Selected: " + displayName(pkgUri));
        pkgLabel.setPadding(dp(2), dp(8), 0, 0);
        col.addView(pkgLabel);

        col.addView(Ui.section(this, "2. License"));
        zrifField = Ui.edit(this, "Paste the zRIF text here", keepZrif);
        zrifField.setSingleLine(false);
        zrifField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        zrifField.setMinLines(2);
        zrifField.setMaxLines(4);
        zrifField.setGravity(Gravity.TOP | Gravity.START);
        col.addView(zrifField, Ui.fullWidth(this, 4));
        col.addView(Ui.button(this, "Paste", false, () -> {
            ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
            if (cm != null && cm.hasPrimaryClip() && cm.getPrimaryClip().getItemCount() > 0) {
                CharSequence t = cm.getPrimaryClip().getItemAt(0).coerceToText(this);
                zrifField.setText(t == null ? "" : t.toString().trim());
            }
        }), Ui.fullWidth(this, 10));
        col.addView(Ui.button(this, "Pick work.bin / .rif file", false, () -> openPicker(REQ_LIC)), Ui.fullWidth(this, 10));
        licLabel = Ui.hint(this, licenseBytes == null ? "" : "License file: " + licenseName);
        licLabel.setPadding(dp(2), dp(8), 0, 0);
        col.addView(licLabel);

        col.addView(Ui.button(this, "Start import", true, this::startImport), Ui.fullWidth(this, 22));
        if (GameImporter.isComplete(filesDir)) {
            col.addView(Ui.button(this, "Back", false, () -> show(S_SETTINGS, this::buildSettings)), Ui.fullWidth(this, 10));
        }
        TextView note = Ui.hint(this, "Needs about 4 GB of free space while importing (about 1.6 GB remain afterwards). Importing takes a few minutes; "
                + "keep the app open and the screen on. Only Gravity Rush (PCSA00011, version 01.01) is supported.");
        note.setPadding(0, dp(18), 0, 0);
        col.addView(note);
        setScreen(sv[0]);
    }

    private void openPicker(int req) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, req);
    }

    private String displayName(Uri u) {
        String name = u.getLastPathSegment();
        try (android.database.Cursor c = getContentResolver().query(u, new String[] {android.provider.OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                name = c.getString(0);
            }
        } catch (Exception ignored) {
        }
        return name;
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (res != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        Uri u = data.getData();
        if (req == REQ_SAVE_TREE || req == REQ_SAVE_ZIP || req == REQ_SAVE_OUT) {
            runSaveTransfer(req, u);
            return;
        }
        if (req == REQ_PKG) {
            pkgUri = u;
            if (pkgLabel != null) {
                pkgLabel.setText("Selected: " + displayName(u));
            }
        } else if (req == REQ_LIC) {
            try (java.io.InputStream in = getContentResolver().openInputStream(u)) {
                byte[] buf = new byte[8192];
                int n = 0, k;
                while (n < buf.length && (k = in.read(buf, n, buf.length - n)) > 0) {
                    n += k;
                }
                licenseBytes = java.util.Arrays.copyOf(buf, n);
                licenseName = displayName(u);
                if (licLabel != null) {
                    licLabel.setText("License file: " + licenseName + " (" + n + " bytes)");
                }
            } catch (Exception e) {
                Toast.makeText(this, "Cannot read the license file: " + e, Toast.LENGTH_LONG).show();
            }
        }
    }

    /** Save import (folder / zip) and export (zip) on a worker thread; result shown in a dialog. */
    private void runSaveTransfer(final int req, final Uri u) {
        Toast.makeText(this, req == REQ_SAVE_OUT ? "Exporting save..." : "Importing save...", Toast.LENGTH_SHORT).show();
        final File fdir = new File(filesDir);
        new Thread(() -> {
            String msg;
            boolean ok = true;
            File tmp = null;
            try {
                if (req == REQ_SAVE_OUT) {
                    msg = SaveTransfer.exportSave(getContentResolver(), fdir, u);
                } else if (req == REQ_SAVE_TREE) {
                    msg = SaveTransfer.importSave(SaveTransfer.listTree(getContentResolver(), u), fdir);
                } else {
                    tmp = SaveTransfer.copyToCache(getContentResolver(), u, getCacheDir());
                    try (java.util.zip.ZipFile zf = new java.util.zip.ZipFile(tmp)) {
                        msg = SaveTransfer.importSave(SaveTransfer.listZip(zf), fdir);
                    }
                }
            } catch (Exception e) {
                ok = false;
                msg = String.valueOf(e.getMessage() != null ? e.getMessage() : e);
            } finally {
                if (tmp != null) {
                    tmp.delete();
                }
            }
            final String m = msg;
            final boolean good = ok;
            runOnUiThread(() -> {
                showMessage(req == REQ_SAVE_OUT ? (good ? "Save exported" : "Export failed") : (good ? "Save imported" : "Import failed"), m);
                if (req != REQ_SAVE_OUT) prefs.edit().putInt(P_SLOT, -1).apply();
            });
        }).start();
    }

    private void showMessage(String title, String msg) {
        dialog().setTitle(title).setMessage(msg).setPositiveButton("OK", null).show();
    }

    private void startImport() {
        if (importing) {
            return;
        }
        if (pkgUri == null) {
            showMessage("No package", "Pick the game's .pkg file first (button 1).");
            return;
        }
        String zr = zrifField.getText().toString().trim();
        byte[] rif = null;
        if (licenseBytes != null && licenseBytes.length >= 0x100 && licenseBytes.length <= 0x400) {
            rif = licenseBytes;     // work.bin / .rif (512 bytes)
        } else if (licenseBytes != null && zr.isEmpty()) {
            zr = new String(licenseBytes, java.nio.charset.StandardCharsets.US_ASCII).trim();   // a text file holding the zRIF
        }
        if (rif == null && zr.isEmpty()) {
            showMessage("No license", "Paste the zRIF text or pick the work.bin / .rif file.");
            return;
        }
        final ParcelFileDescriptor pfd;
        try {
            pfd = getContentResolver().openFileDescriptor(pkgUri, "r");
        } catch (Exception e) {
            showMessage("Cannot open the file", String.valueOf(e));
            return;
        }
        if (pfd == null) {
            showMessage("Cannot open the file", "The file provider refused access.");
            return;
        }
        final long size = pfd.getStatSize();
        long free = new File(filesDir).getUsableSpace();
        long need = size + (size >> 4) + (200L << 20);
        if (size > 0 && free < need) {
            try {
                pfd.close();
            } catch (IOException ignored) {
            }
            showMessage("Not enough free space", String.format(Locale.US, "Importing needs about %.1f GB free, only %.1f GB available.", need / 1e9, free / 1e9));
            return;
        }
        show(S_PROGRESS, this::buildProgressUi);
        importing = true;
        cancelFlag = false;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        final String zrFinal = zr;
        final byte[] rifFinal = rif;
        new Thread(() -> {
            int rc = GameImporter.run(pfd.getFd(), size, zrFinal.isEmpty() ? null : zrFinal, rifFinal, filesDir, (phase, done, total, item) -> {
                int pct = total > 0 ? (int) (done * 1000 / total) : 0;
                int overall;
                String text;
                switch (phase) {
                    case GameImporter.PH_EXTRACT:
                        overall = pct / 2;
                        text = "Copying game files\n" + item;
                        break;
                    case GameImporter.PH_DECRYPT:
                        overall = 500 + pct / 2;
                        text = "Decrypting game data\n" + item;
                        break;
                    case GameImporter.PH_FINISH:
                        overall = 1000;
                        text = "Finishing";
                        break;
                    default:
                        overall = 0;
                        text = "Preparing";
                }
                final int o = overall;
                final String t = text;
                runOnUiThread(() -> {
                    progressValue = o;
                    progressMsg = t;
                    if (progressBar != null) {
                        progressBar.set(o);
                        progressText.setText(t);
                        progressPct.setText((o / 10) + "%");
                    }
                });
                return cancelFlag;
            });
            final String msg = GameImporter.message();
            try {
                pfd.close();
            } catch (IOException ignored) {
            }
            importing = false;
            runOnUiThread(() -> {
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                if (rc == GameImporter.OK) {
                    pkgUri = null;
                    licenseBytes = null;
                    Toast.makeText(this, "Game imported. You can delete the .pkg now.", Toast.LENGTH_LONG).show();
                    show(S_HOME, this::buildHome);
                } else {
                    show(S_IMPORT, this::buildImportUi);
                    if (rc != GameImporter.ERR_CANCELLED) {
                        showMessage("Import failed", msg);
                    }
                }
            });
        }, "gr-import").start();
    }

    private Ui.Bar progressBar;
    private TextView progressText, progressPct;
    private int progressValue;
    private String progressMsg = "Preparing";

    private void buildProgressUi() {
        FrameLayout f = new FrameLayout(this);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setPadding(dp(32), dp(24), dp(32), dp(24));
        col.addView(Ui.logo(this, 100, false));
        TextView t = Ui.caps(this, "Installing game", 13, Ui.DIM2);
        t.setPadding(dp(2), dp(24), 0, 0);
        col.addView(t);
        progressBar = new Ui.Bar(this);
        LinearLayout.LayoutParams bl = new LinearLayout.LayoutParams(dp(240), dp(2));
        bl.topMargin = dp(20);
        col.addView(progressBar, bl);
        progressPct = Ui.caps(this, (progressValue / 10) + "%", 11, Ui.TEAL);
        progressPct.setPadding(0, dp(12), 0, 0);
        col.addView(progressPct);
        progressText = Ui.hint(this, progressMsg);
        progressText.setGravity(Gravity.CENTER);
        progressText.setPadding(0, dp(8), 0, dp(20));
        col.addView(progressText);
        progressBar.set(progressValue);
        col.addView(Ui.button(this, "Cancel", false, () -> {
            cancelFlag = true;
            progressText.setText("Cancelling...");
        }), new LinearLayout.LayoutParams(dp(240), ViewGroup.LayoutParams.WRAP_CONTENT));
        f.addView(col, Ui.center(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setScreen(f);
    }

    /** Back: one level up (save list / settings / import -> home), blocked while importing or loading, else leave the app. */
    private void handleBack() {
        if (importing) {
            Toast.makeText(this, "Install in progress - use Cancel to stop it.", Toast.LENGTH_SHORT).show();
            return;
        }
        if (screen == S_LOADING) {
            return;
        }
        boolean complete = GameImporter.isComplete(filesDir);
        if (screen == S_IMPORT && complete) {
            show(S_SETTINGS, this::buildSettings);
        } else if ((screen == S_SETTINGS || screen == S_SAVES) && complete) {
            show(S_HOME, this::buildHome);
        } else {
            finish();
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        handleBack();   // API < 33 (and back-gesture fallback); 33+ uses the OnBackInvokedCallback registered in onCreate
    }

    private void registerBackCallback() {
        if (Build.VERSION.SDK_INT >= 33) {
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::handleBack);
        }
    }
}
