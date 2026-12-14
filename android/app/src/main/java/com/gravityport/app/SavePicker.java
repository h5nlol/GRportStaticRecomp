package com.gravityport.app;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.PopupWindow;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.function.IntConsumer;

/**
 * The game's Load / Save slot list (SceSaveDataDialog list mode), drawn over the running game surface in the launcher's design language.
 * A PopupWindow (like GameMenu / TouchControls: NativeActivity does not draw views in its decor), so the render loop keeps going.
 * Touch: tap a card. Gamepad: the native input handler forwards D-pad / left stick / Cross / Circle (and Back) to {@link #key(int)}.
 * Save mode: tapping an existing slot asks "Overwrite?" first; empty slots are shown as "Empty slot". The result (slot id or -1 = cancel)
 * goes to the callback, which hands it to native (MainActivity.nativePickResult -> plat_savedata_pick).
 */
final class SavePicker {
    static final int UP = 0, DOWN = 1, LEFT = 2, RIGHT = 3, OK = 4, CANCEL = 5;

    private final Activity act;
    private final int mode;               // 1 save, 2 load
    private final int initialFocus;
    private final int[] ids, exists;
    private final String[] titles, subs, details, dates, icons;
    private final IntConsumer done;
    private PopupWindow win;
    private FrameLayout panelHost;
    private boolean finished;

    // navigation state of the visible stage
    private final List<View> items = new ArrayList<>();
    private final List<Runnable> actions = new ArrayList<>();
    private int sel;
    private ScrollView scroll;
    private LinearLayout listCol;
    private boolean confirming;

    SavePicker(Activity act, int mode, int focus, int[] ids, int[] exists, String[] titles, String[] subs, String[] details, String[] dates,
               String[] icons, IntConsumer done) {
        this.act = act;
        this.mode = mode;
        this.initialFocus = focus;
        this.ids = ids;
        this.exists = exists;
        this.titles = titles;
        this.subs = subs;
        this.details = details;
        this.dates = dates;
        this.icons = icons;
        this.done = done;
    }

    private int dp(float v) {
        return Ui.dp(act, v);
    }

    boolean isOpen() {
        return !finished;
    }

    /** UI thread */
    void show() {
        if (finished) return;
        final View decor = act.getWindow().getDecorView();
        if (decor.getWindowToken() == null || decor.getWidth() <= 0) {
            decor.postDelayed(this::show, 100);
            return;
        }
        int sw = decor.getWidth(), sh = decor.getHeight();
        FrameLayout root = new FrameLayout(act);
        root.setBackgroundColor(0xCC060B10);
        root.setClickable(true);   // swallow touches that miss the panel
        panelHost = new FrameLayout(act);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(Math.min(dp(620), sw - dp(24)), ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER_HORIZONTAL);
        lp.topMargin = dp(12);
        lp.bottomMargin = dp(12);
        root.addView(panelHost, lp);
        PopupWindow p = new PopupWindow(root, sw, sh, false);
        p.setTouchable(true);
        p.setClippingEnabled(false);
        p.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        try {
            p.showAtLocation(decor, Gravity.TOP | Gravity.START, 0, 0);
        } catch (RuntimeException e) {
            finish(-1);
            return;
        }
        win = p;
        listStage();
    }

    private LinearLayout panel(String head, String sub) {
        panelHost.removeAllViews();
        items.clear();
        actions.clear();
        LinearLayout p = new LinearLayout(act);
        p.setOrientation(LinearLayout.VERTICAL);
        p.setBackground(new Ui.Bg());
        LinearLayout hd = new LinearLayout(act);
        hd.setGravity(Gravity.CENTER_VERTICAL);
        hd.setPadding(dp(20), dp(14), dp(20), dp(8));
        hd.addView(Ui.logo(act, 30, false));
        LinearLayout ht = new LinearLayout(act);
        ht.setOrientation(LinearLayout.VERTICAL);
        ht.setPadding(dp(12), 0, 0, 0);
        ht.addView(Ui.title(act, head, 15));
        TextView s = Ui.caps(act, sub, 10, Ui.TEAL);
        s.setPadding(0, dp(4), 0, 0);
        ht.addView(s);
        hd.addView(ht);
        p.addView(hd);
        panelHost.addView(p, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        return p;
    }

    // ------------------------------------------------------------------ stage 1: slot list
    private void listStage() {
        confirming = false;
        final boolean save = mode == 1;
        LinearLayout p = panel(save ? "Save game" : "Load game", save ? "Choose a slot to save to" : "Choose a save to load");
        scroll = new ScrollView(act);
        scroll.setVerticalScrollBarEnabled(false);
        LinearLayout col = new LinearLayout(act);
        listCol = col;
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(4), dp(20), dp(8));
        scroll.addView(col, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        p.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        int first = -1, focusIdx = -1;
        for (int i = 0; i < ids.length; i++) {
            final int idx = i;
            View card = slotCard(i);
            col.addView(card, Ui.fullWidth(act, i == 0 ? 6 : 8));
            add(card, () -> chosen(idx));
            if (first < 0 && exists[i] != 0) first = items.size() - 1;
            if (ids[i] == initialFocus) focusIdx = items.size() - 1;
        }
        View cancel = Ui.button(act, "Cancel", false, () -> { });
        LinearLayout.LayoutParams cl = Ui.fullWidth(act, 0);
        cl.setMargins(dp(20), dp(8), dp(20), dp(14));
        p.addView(cancel, cl);
        add(cancel, () -> finish(-1));
        // start on the game's focused slot (save), else the first existing slot
        select(focusIdx >= 0 ? focusIdx : Math.max(first, 0));
    }

    private void add(View v, Runnable action) {
        final int i = items.size();
        items.add(v);
        actions.add(action);
        v.setClickable(true);
        v.setFocusable(false);
        v.setOnClickListener(x -> {
            select(i);
            action.run();
        });
    }

    private View slotCard(int i) {
        boolean has = exists[i] != 0;
        LinearLayout c = new LinearLayout(act);
        c.setOrientation(LinearLayout.HORIZONTAL);
        c.setGravity(Gravity.CENTER_VERTICAL);
        c.setBackground(Ui.cardBg(act, false));
        c.setPadding(dp(14), dp(10), dp(14), dp(10));
        c.setMinimumHeight(dp(64));
        if (has && icons[i] != null && !icons[i].isEmpty()) {
            Bitmap bm = null;
            try {
                BitmapFactory.Options o = new BitmapFactory.Options();
                o.inSampleSize = 2;
                bm = BitmapFactory.decodeFile(icons[i], o);
            } catch (RuntimeException ignored) {
            }
            if (bm != null) {
                ImageView iv = new ImageView(act);
                iv.setImageBitmap(bm);
                iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
                LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(96), dp(54));
                ilp.rightMargin = dp(14);
                c.addView(iv, ilp);
            }
        }
        LinearLayout tx = new LinearLayout(act);
        tx.setOrientation(LinearLayout.VERTICAL);
        String name = has ? (titles[i].isEmpty() ? "Slot " + ids[i] : titles[i]) : "Empty slot";
        LinearLayout top = new LinearLayout(act);
        top.setGravity(Gravity.CENTER_VERTICAL);
        TextView nm = Ui.text(act, name.toUpperCase(Locale.ROOT), 13, has ? Ui.TEXT : Ui.DIM, true, 0.14f);
        top.addView(nm, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        if (has && !dates[i].isEmpty()) top.addView(Ui.text(act, dates[i], 11, Ui.DIM2, false, 0.02f));
        tx.addView(top);
        if (has) {
            if (!subs[i].isEmpty()) {
                TextView e = Ui.text(act, subs[i], 13, Ui.TEXT, false, 0.01f);
                e.setPadding(0, dp(4), 0, 0);
                tx.addView(e);
            }
            if (!details[i].isEmpty()) {
                TextView d = Ui.text(act, details[i].replace('\n', ' '), 11, Ui.DIM, false, 0.02f);
                d.setPadding(0, dp(3), 0, 0);
                d.setMaxLines(2);
                tx.addView(d);
            }
        } else {
            TextView e = Ui.text(act, "No data - save here", 12, Ui.DIM, false, 0.02f);
            e.setPadding(0, dp(4), 0, 0);
            tx.addView(e);
        }
        c.addView(tx, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        return c;
    }

    private void chosen(int idx) {
        if (mode == 1 && exists[idx] != 0) confirmStage(idx);
        else finish(ids[idx]);
    }

    // ------------------------------------------------------------------ stage 2: overwrite?
    private void confirmStage(final int idx) {
        confirming = true;
        String nm = titles[idx].isEmpty() ? "Slot " + ids[idx] : titles[idx];
        LinearLayout p = panel("Overwrite?", nm);
        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(8), dp(20), dp(16));
        p.addView(col, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        col.addView(slotCard(idx), Ui.fullWidth(act, 4));
        TextView h = Ui.hint(act, "The existing save in this slot will be replaced.");
        h.setPadding(0, dp(12), 0, dp(4));
        col.addView(h);
        View yes = Ui.button(act, "Overwrite", true, () -> { });
        col.addView(yes, Ui.fullWidth(act, 12));
        add(yes, () -> finish(ids[idx]));
        View no = Ui.button(act, "Back", false, () -> { });
        col.addView(no, Ui.fullWidth(act, 10));
        add(no, this::listStage);
        scroll = null;
        listCol = null;
        select(1);   // default to the safe choice
    }

    // ------------------------------------------------------------------ selection / input
    private void select(int i) {
        if (items.isEmpty()) return;
        sel = Math.max(0, Math.min(items.size() - 1, i));
        for (int k = 0; k < items.size(); k++) items.get(k).setBackground(Ui.cardBg(act, k == sel));
        final View v = items.get(sel);
        final ScrollView sv = scroll;
        if (sv != null && v.getParent() == listCol) {
            sv.post(() -> {
                int t = v.getTop(), b = v.getBottom(), st = sv.getScrollY(), h = sv.getHeight();
                if (t < st) sv.smoothScrollTo(0, Math.max(0, t - dp(8)));
                else if (b > st + h) sv.smoothScrollTo(0, b - h + dp(8));
            });
        }
    }

    /** gamepad / key command (UI thread) */
    void key(int cmd) {
        if (finished || items.isEmpty()) return;
        switch (cmd) {
            case UP:
            case LEFT:
                select(sel - 1);
                break;
            case DOWN:
            case RIGHT:
                select(sel + 1);
                break;
            case OK:
                actions.get(sel).run();
                break;
            case CANCEL:
                if (confirming) listStage(); else finish(-1);
                break;
            default:
                break;
        }
    }

    private void finish(int slot) {
        if (finished) return;
        dismiss();
        done.accept(slot);
    }

    /** close without answering (the game aborted the dialog) */
    void dismiss() {
        finished = true;
        if (win != null) {
            try { win.dismiss(); } catch (RuntimeException ignored) { }
            win = null;
        }
    }
}
