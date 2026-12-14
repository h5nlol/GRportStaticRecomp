package com.gravityport.app;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.PopupWindow;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * In-game menu: a slide-in panel styled like the launcher plus a thin edge strip on the left screen edge that pulls it out.
 *
 * NativeActivity does not draw views inside its decor view, so everything here is a PopupWindow (like TouchControls).
 * The edge strip is only {@link #STRIP_DP} wide, so the game keeps all other touch input; while the panel is open a
 * full-screen scrim window takes the touches (tap outside / swipe the panel left / Resume closes it).
 */
final class GameMenu {
    static final int STRIP_DP = 20;

    interface Host {
        boolean fpsOn();
        void setFps(boolean on);
        boolean hideOverlay();
        void setHideOverlay(boolean hide);
        String touchMode();               // "auto" | "on" | "off"
        void setTouchMode(String mode);
        void recenter();
        void shareLog();
        void captureEffects();            // writes the draw-ring capture trigger (needs Settings > Graphics debug > Effects capture)
        void openLauncherSettings();
        void quitToLauncher();
        void quitGame();
        void onMenuClosed();
    }

    private final Activity act;
    private final Host host;
    private PopupWindow strip, panelWin;
    private View panel;
    private boolean open;
    private ValueAnimator anim;

    GameMenu(Activity act, Host host) {
        this.act = act;
        this.host = host;
    }

    boolean isOpen() {
        return open;
    }

    private int dp(float v) {
        return Ui.dp(act, v);
    }

    // ------------------------------------------------------------------ edge strip
    /** (Re)creates the edge strip; call again when the window size changed. */
    void attachStrip() {
        detachStrip();
        final View decor = act.getWindow().getDecorView();
        if (decor.getWindowToken() == null || decor.getHeight() <= 0) return;
        final int W = dp(STRIP_DP);
        View v = new View(act) {
            private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

            @Override
            protected void onDraw(Canvas c) {
                if (host.hideOverlay()) return;
                p.setColor(Ui.alpha(Ui.TEAL, 0.5f));
                float w = dp(4), h = dp(56), x = dp(3), y = (getHeight() - h) / 2f;
                c.drawRoundRect(x, y, x + w, y + h, w / 2, w / 2, p);
            }
        };
        final float slop = ViewConfiguration.get(act).getScaledTouchSlop();
        final float[] down = new float[3];
        v.setOnTouchListener((view, e) -> {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    down[0] = e.getRawX();
                    down[1] = e.getRawY();
                    down[2] = 1;
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (down[2] == 1 && e.getRawX() - down[0] > Math.max(slop, dp(18))) {
                        down[2] = 0;
                        open();
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                    if (down[2] == 1 && Math.abs(e.getRawX() - down[0]) < slop && Math.abs(e.getRawY() - down[1]) < slop) open();   // tap on the handle
                    down[2] = 0;
                    return true;
                default:
                    return true;
            }
        });
        PopupWindow p = new PopupWindow(v, W, decor.getHeight(), false);
        p.setTouchable(true);
        p.setClippingEnabled(false);
        p.setSplitTouchEnabled(true);
        p.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        try {
            p.showAtLocation(decor, Gravity.TOP | Gravity.START, 0, 0);
            strip = p;
        } catch (RuntimeException e) {
            // window gone
        }
    }

    private void detachStrip() {
        if (strip != null) {
            try { strip.dismiss(); } catch (RuntimeException ignored) { }
            strip = null;
        }
    }

    void invalidateStrip() {
        if (strip != null) strip.getContentView().invalidate();
    }

    // ------------------------------------------------------------------ panel
    void toggle() {
        if (open) close(); else open();
    }

    void open() {
        if (open) return;
        if (anim != null) anim.cancel();
        if (panelWin != null) {
            try { panelWin.dismiss(); } catch (RuntimeException ignored) { }
            panelWin = null;
        }
        if (!build()) return;
        open = true;
        slide(true);
    }

    void close() {
        if (!open) return;
        open = false;
        slide(false);
    }

    /** dismiss immediately (activity going away) */
    void dismissNow() {
        open = false;
        if (anim != null) anim.cancel();
        if (panelWin != null) {
            try { panelWin.dismiss(); } catch (RuntimeException ignored) { }
            panelWin = null;
        }
        detachStrip();
    }

    /** re-add the panel window on top of other popups (touch controls were re-created) without animating */
    void bringToFront() {
        if (!open) return;
        if (panelWin != null) {
            try { panelWin.dismiss(); } catch (RuntimeException ignored) { }
            panelWin = null;
        }
        if (build()) slideTo(1f);
    }

    private void slide(boolean in) {
        if (anim != null) anim.cancel();
        final float from = in ? 0f : 1f, to = in ? 1f : 0f;
        anim = ValueAnimator.ofFloat(from, to);
        anim.setDuration(in ? 190 : 150);
        anim.addUpdateListener(a -> slideTo((float) a.getAnimatedValue()));
        if (!in) {
            anim.addListener(new android.animation.AnimatorListenerAdapter() {
                @Override
                public void onAnimationEnd(android.animation.Animator a) {
                    if (!open && panelWin != null) {
                        try { panelWin.dismiss(); } catch (RuntimeException ignored) { }
                        panelWin = null;
                        host.onMenuClosed();
                    }
                }
            });
        }
        anim.start();
    }

    private View scrim;
    private int panelW;

    private void slideTo(float f) {
        if (panel == null || scrim == null) return;
        panel.setTranslationX(-panelW * (1f - f));
        scrim.setAlpha(f);
    }

    private boolean build() {
        final View decor = act.getWindow().getDecorView();
        if (decor.getWindowToken() == null) return false;
        final int W = decor.getWidth(), H = decor.getHeight();
        panelW = Math.min(dp(340), Math.max(dp(250), Math.round(W * 0.46f)));

        FrameLayout rootView = new FrameLayout(act);
        scrim = new View(act);
        scrim.setBackgroundColor(0x99060B10);
        scrim.setOnClickListener(v -> close());
        rootView.addView(scrim, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        final float slop = ViewConfiguration.get(act).getScaledTouchSlop();
        LinearLayout p = new LinearLayout(act) {
            private float dx0, dy0;
            private boolean swiping;

            @Override
            public boolean onInterceptTouchEvent(MotionEvent e) {
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        dx0 = e.getRawX();
                        dy0 = e.getRawY();
                        swiping = false;
                        break;
                    case MotionEvent.ACTION_MOVE:
                        float dx = e.getRawX() - dx0, dy = e.getRawY() - dy0;
                        if (-dx > Math.max(slop * 2, dp(24)) && -dx > Math.abs(dy) * 1.5f) {
                            swiping = true;
                            close();
                            return true;
                        }
                        break;
                    default:
                        break;
                }
                return false;
            }

            @Override
            public boolean onTouchEvent(MotionEvent e) {
                return true;   // swallow touches on the panel background
            }
        };
        p.setOrientation(LinearLayout.VERTICAL);
        p.setBackground(new Ui.Bg());
        GradientDrawable edge = new GradientDrawable();
        edge.setColor(Ui.alpha(Ui.TEAL, .45f));
        panel = p;

        // header
        LinearLayout head = new LinearLayout(act);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.setPadding(dp(20), dp(16), dp(20), dp(8));
        head.addView(Ui.logo(act, 34, false));
        LinearLayout ht = new LinearLayout(act);
        ht.setOrientation(LinearLayout.VERTICAL);
        ht.setPadding(dp(12), 0, 0, 0);
        ht.addView(Ui.title(act, "Gravity Rush", 15));
        TextView sub = Ui.caps(act, "Paused · native port", 10, Ui.TEAL);
        sub.setPadding(0, dp(4), 0, 0);
        ht.addView(sub);
        head.addView(ht);
        p.addView(head);

        ScrollView sv = new ScrollView(act);
        sv.setVerticalScrollBarEnabled(false);
        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(4), dp(20), dp(16));
        sv.addView(col, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        p.addView(sv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        col.addView(Ui.button(act, "Resume", true, this::close), Ui.fullWidth(act, 6));
        col.addView(Ui.section(act, "Live settings"));
        col.addView(Ui.toggleRow(act, "FPS overlay", null, host.fpsOn(), host::setFps));
        col.addView(Ui.toggleRow(act, "Hide overlay buttons", null, host.hideOverlay(), on -> {
            host.setHideOverlay(on);
            invalidateStrip();
        }));
        String tm = host.touchMode();
        col.addView(Ui.segmentedRow(act, "Touch controls", null, new String[] {"Auto", "On", "Off"},
                tm.equals("on") ? 1 : tm.equals("off") ? 2 : 0, i -> {
                    host.setTouchMode(i == 1 ? "on" : i == 2 ? "off" : "auto");
                    p.post(this::bringToFront);
                }));
        col.addView(Ui.section(act, "Tools"));
        col.addView(Ui.button(act, "Recenter gyro", false, () -> {
            host.recenter();
            close();
        }), Ui.fullWidth(act, 6));
        col.addView(Ui.button(act, "Capture effects log", false, host::captureEffects), Ui.fullWidth(act, 6));
        col.addView(Ui.button(act, "Share log", false, host::shareLog), Ui.fullWidth(act, 10));
        col.addView(Ui.button(act, "Settings", false, host::openLauncherSettings), Ui.fullWidth(act, 10));
        col.addView(Ui.section(act, "Exit"));
        col.addView(Ui.button(act, "Quit to launcher", false, host::quitToLauncher), Ui.fullWidth(act, 6));
        col.addView(Ui.button(act, "Quit game", false, host::quitGame), Ui.fullWidth(act, 10));

        FrameLayout.LayoutParams plp = new FrameLayout.LayoutParams(panelW, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.START);
        rootView.addView(p, plp);
        View line = new View(act);
        line.setBackgroundColor(Ui.alpha(Ui.TEAL, .45f));
        FrameLayout.LayoutParams llp = new FrameLayout.LayoutParams(Math.max(1, dp(1)), ViewGroup.LayoutParams.MATCH_PARENT, Gravity.START);
        llp.leftMargin = panelW - Math.max(1, dp(1));
        rootView.addView(line, llp);
        line.setTag("edge");
        // keep the line attached to the panel while sliding
        p.getViewTreeObserver().addOnPreDrawListener(() -> {
            line.setTranslationX(p.getTranslationX());
            return true;
        });

        PopupWindow win = new PopupWindow(rootView, W, H, false);
        win.setTouchable(true);
        win.setClippingEnabled(false);
        win.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        try {
            win.showAtLocation(decor, Gravity.TOP | Gravity.START, 0, 0);
        } catch (RuntimeException e) {
            return false;
        }
        panelWin = win;
        slideTo(0f);
        return true;
    }
}
