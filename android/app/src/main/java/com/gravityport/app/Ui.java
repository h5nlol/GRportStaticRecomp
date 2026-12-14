package com.gravityport.app;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.RadialGradient;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.Locale;

/**
 * Design language of the launcher and the in-game menu (dark navy / teal, wide-spaced caps, thin teal-bordered cards,
 * segmented controls, pill toggles). Plain Android views + a few drawables, no dependencies. The system sans is used
 * (light for titles, medium for buttons) with letter spacing.
 */
final class Ui {
    static final int BG = 0xFF0F161E, BG_TOP = 0xFF1A2A35, TEAL = 0xFF6FD3DB, TEXT = 0xFFE8F4F6, DIM = 0xFF9FB3B8, DIM2 = 0xFFB8CDD1;
    static final int LINE = 0x2E6FD3DB, EDGE = 0x736FD3DB;   // 18 % and 45 % teal

    private Ui() {
    }

    interface Change<T> {
        void on(T v);
    }

    static int dp(Context c, float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, c.getResources().getDisplayMetrics()));
    }

    static int alpha(int color, float a) {
        return (color & 0xFFFFFF) | (Math.round(a * 255) << 24);
    }

    // ------------------------------------------------------------------ text
    static TextView text(Context c, CharSequence s, float sp, int color, boolean medium, float letterSpacingEm) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextColor(color);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTypeface(Typeface.create(medium ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        t.setLetterSpacing(letterSpacingEm);
        t.setIncludeFontPadding(false);
        return t;
    }

    /** big light title, wide letter spacing, upper case */
    static TextView title(Context c, String s, float sp) {
        TextView t = text(c, s.toUpperCase(Locale.ROOT), sp, TEXT, false, 0.30f);
        t.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
        return t;
    }

    /** small muted caps label (section headers, captions) */
    static TextView caps(Context c, String s, float sp, int color) {
        return text(c, s.toUpperCase(Locale.ROOT), sp, color, false, 0.14f);
    }

    static TextView body(Context c, CharSequence s) {
        return text(c, s, 15, TEXT, false, 0.01f);
    }

    static TextView hint(Context c, CharSequence s) {
        TextView t = text(c, s, 12, DIM, false, 0.02f);
        t.setLineSpacing(0, 1.2f);
        return t;
    }

    static ImageView logo(Context c, int sizeDp, boolean teal) {
        ImageView v = new ImageView(c);
        v.setImageResource(teal ? R.drawable.logo_cat_teal : R.drawable.logo_cat);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        return v;
    }

    // ------------------------------------------------------------------ background
    static final class Bg extends Drawable {
        private final Paint p = new Paint();
        private int w, h;

        @Override
        protected void onBoundsChange(android.graphics.Rect b) {
            w = b.width();
            h = b.height();
            if (w <= 0 || h <= 0) return;
            // CSS: radial-gradient(120% 60% at 50% 0%, #1a2a35, #0f161e 60%)
            RadialGradient g = new RadialGradient(0, 0, 1f, new int[] {BG_TOP, BG}, new float[] {0f, 0.6f}, Shader.TileMode.CLAMP);
            Matrix m = new Matrix();
            m.setScale(1.2f * w, 0.6f * h);
            m.postTranslate(w / 2f, 0);
            g.setLocalMatrix(m);
            p.setShader(g);
        }

        @Override
        public void draw(Canvas c) {
            c.drawRect(getBounds(), p);
        }

        @Override
        public void setAlpha(int a) {
        }

        @Override
        public void setColorFilter(ColorFilter f) {
        }

        @Override
        public int getOpacity() {
            return PixelFormat.OPAQUE;
        }
    }

    // ------------------------------------------------------------------ cards, buttons
    private static GradientDrawable box(Context c, int fill, int stroke) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(c, 2));
        g.setStroke(Math.max(1, dp(c, 1)), stroke);
        return g;
    }

    static Drawable cardBg(Context c, boolean primary) {
        GradientDrawable n, pr;
        if (primary) {
            n = new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT, new int[] {alpha(TEAL, .38f), alpha(TEAL, .10f)});
            n.setCornerRadius(dp(c, 2));
            n.setStroke(Math.max(1, dp(c, 1)), TEAL);
            pr = new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT, new int[] {alpha(TEAL, .55f), alpha(TEAL, .22f)});
            pr.setCornerRadius(dp(c, 2));
            pr.setStroke(Math.max(1, dp(c, 1)), TEAL);
        } else {
            n = box(c, alpha(TEAL, .07f), EDGE);
            pr = box(c, alpha(TEAL, .22f), TEAL);
        }
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {android.R.attr.state_pressed}, pr);
        s.addState(new int[] {}, n);
        return s;
    }

    /** chevron drawn as two lines */
    static final class Chevron extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        Chevron(Context c) {
            super(c);
            p.setStyle(Paint.Style.STROKE);
            p.setColor(TEAL);
            p.setStrokeWidth(dp(c, 1.6f));
            p.setStrokeCap(Paint.Cap.ROUND);
            p.setStrokeJoin(Paint.Join.ROUND);
        }

        @Override
        protected void onDraw(Canvas c) {
            float s = getWidth() / 16f;
            path.reset();
            path.moveTo(6 * s, 3 * s);
            path.lineTo(11 * s, 8 * s);
            path.lineTo(6 * s, 13 * s);
            c.drawPath(path, p);
        }
    }

    static View chevron(Context c) {
        View v = new Chevron(c);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, 16), dp(c, 16)));
        return v;
    }

    /** Full-width bordered button: caps label left, chevron right. */
    static LinearLayout button(Context c, String label, boolean primary, Runnable click) {
        LinearLayout b = new LinearLayout(c);
        b.setOrientation(LinearLayout.HORIZONTAL);
        b.setGravity(Gravity.CENTER_VERTICAL);
        b.setBackground(cardBg(c, primary));
        b.setPadding(dp(c, 18), 0, dp(c, 18), 0);
        b.setMinimumHeight(dp(c, 52));
        b.setClickable(true);
        b.setFocusable(true);
        TextView t = text(c, label.toUpperCase(Locale.ROOT), 13, TEXT, true, 0.16f);
        b.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        b.addView(chevron(c));
        b.setOnClickListener(v -> click.run());
        b.setTag(t);
        return b;
    }

    static void setButtonLabel(View button, String s) {
        ((TextView) button.getTag()).setText(s.toUpperCase(Locale.ROOT));
    }

    static LinearLayout.LayoutParams fullWidth(Context c, int topMarginDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(c, topMarginDp);
        return lp;
    }

    // ------------------------------------------------------------------ settings rows
    static TextView section(Context c, String name) {
        TextView t = caps(c, name, 12, TEAL);
        t.setPadding(0, dp(c, 28), 0, dp(c, 6));
        return t;
    }

    private static LinearLayout rowBase(Context c, boolean horizontal) {
        LinearLayout r = new LinearLayout(c);
        r.setOrientation(horizontal ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        r.setPadding(0, dp(c, 12), 0, dp(c, 12));
        r.setMinimumHeight(dp(c, 56));
        if (horizontal) r.setGravity(Gravity.CENTER_VERTICAL);
        r.setBackground(bottomLine(c));
        return r;
    }

    private static Drawable bottomLine(Context c) {
        GradientDrawable line = new GradientDrawable();
        line.setColor(LINE);
        android.graphics.drawable.LayerDrawable ld = new android.graphics.drawable.LayerDrawable(new Drawable[] {line});
        ld.setLayerGravity(0, Gravity.BOTTOM);
        ld.setLayerHeight(0, Math.max(1, dp(c, 1)));
        return ld;
    }

    private static View labelBlock(Context c, String label, String desc) {
        LinearLayout v = new LinearLayout(c);
        v.setOrientation(LinearLayout.VERTICAL);
        v.addView(body(c, label));
        if (desc != null) {
            TextView d = hint(c, desc);
            d.setPadding(0, dp(c, 3), 0, 0);
            v.addView(d);
        }
        return v;
    }

    /** label (+ description) left, pill toggle right */
    static View toggleRow(Context c, String label, String desc, boolean on, Change<Boolean> ch) {
        LinearLayout r = rowBase(c, true);
        r.addView(labelBlock(c, label, desc), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final Pill p = new Pill(c, on);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(c, 48), dp(c, 28));
        lp.leftMargin = dp(c, 16);
        r.addView(p, lp);
        r.setOnClickListener(v -> {
            p.toggle();
            ch.on(p.on);
        });
        return r;
    }

    static final class Pill extends View {
        boolean on;
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

        Pill(Context c, boolean on) {
            super(c);
            this.on = on;
        }

        void toggle() {
            on = !on;
            invalidate();
        }

        @Override
        protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), r = h / 2f, sw = Math.max(1f, dp(getContext(), 1));
            p.setStyle(Paint.Style.FILL);
            p.setColor(on ? alpha(TEAL, .40f) : alpha(TEAL, .06f));
            c.drawRoundRect(sw / 2, sw / 2, w - sw / 2, h - sw / 2, r, r, p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(sw);
            p.setColor(on ? TEAL : EDGE);
            c.drawRoundRect(sw / 2, sw / 2, w - sw / 2, h - sw / 2, r, r, p);
            float kr = (h - 2 * dp(getContext(), 3)) / 2f;
            float cx = on ? w - dp(getContext(), 3) - kr : dp(getContext(), 3) + kr;
            p.setStyle(Paint.Style.FILL);
            p.setColor(on ? TEXT : DIM);
            c.drawCircle(cx, h / 2f, kr, p);
        }
    }

    /** Segmented control: equal-weight options, selected = teal fill with dark text. */
    static final class Segmented extends LinearLayout {
        private final TextView[] items;
        private int sel;

        Segmented(Context c, String[] labels, int selected, Change<Integer> ch) {
            super(c);
            setOrientation(HORIZONTAL);
            setBackground(box(c, Color.TRANSPARENT, EDGE));
            items = new TextView[labels.length];
            sel = selected;
            for (int i = 0; i < labels.length; i++) {
                final int idx = i;
                TextView t = text(c, labels[i].toUpperCase(Locale.ROOT), 12, TEXT, true, 0.08f);
                t.setGravity(Gravity.CENTER);
                t.setSingleLine(true);
                t.setPadding(dp(c, 8), 0, dp(c, 8), 0);
                t.setOnClickListener(v -> {
                    if (idx == sel) return;
                    select(idx);
                    ch.on(idx);
                });
                items[i] = t;
                addView(t, new LayoutParams(0, dp(c, 44), 1f));
            }
            select(selected);
        }

        void select(int i) {
            sel = i;
            for (int k = 0; k < items.length; k++) {
                items[k].setBackgroundColor(k == i ? TEAL : Color.TRANSPARENT);
                items[k].setTextColor(k == i ? BG : TEXT);
            }
        }
    }

    /** label (+ description) above a full-width segmented control */
    static View segmentedRow(Context c, String label, String desc, String[] opts, int selected, Change<Integer> ch) {
        LinearLayout r = rowBase(c, false);
        r.addView(labelBlock(c, label, desc));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(c, 10);
        r.addView(new Segmented(c, opts, selected, ch), lp);
        return r;
    }

    /** label with live value text above a slider. fmt renders the value line. */
    static View sliderRow(Context c, String label, String desc, int max, int progress, Change<Integer> ch, java.util.function.IntFunction<String> fmt) {
        LinearLayout r = rowBase(c, false);
        LinearLayout top = new LinearLayout(c);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.addView(labelBlock(c, label, desc), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView val = text(c, fmt.apply(progress), 13, TEAL, true, 0.08f);
        top.addView(val);
        r.addView(top);
        SeekBar sb = new SeekBar(c);
        sb.setMax(max);
        sb.setProgress(progress);
        sb.setProgressTintList(ColorStateList.valueOf(TEAL));
        sb.setThumbTintList(ColorStateList.valueOf(TEAL));
        sb.setProgressBackgroundTintList(ColorStateList.valueOf(alpha(TEAL, .25f)));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int p, boolean user) {
                val.setText(fmt.apply(p));
                ch.on(p);
            }

            @Override
            public void onStartTrackingTouch(SeekBar s) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar s) {
            }
        });
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 36));
        lp.topMargin = dp(c, 6);
        r.addView(sb, lp);
        return r;
    }

    /** a settings row that is just an action button (full width) with optional description */
    static View actionRow(Context c, String label, String desc, Runnable click) {
        LinearLayout r = new LinearLayout(c);
        r.setOrientation(LinearLayout.VERTICAL);
        r.setPadding(0, dp(c, 8), 0, dp(c, 4));
        r.addView(button(c, label, false, click), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        if (desc != null) {
            TextView d = hint(c, desc);
            d.setPadding(dp(c, 2), dp(c, 6), 0, dp(c, 4));
            r.addView(d);
        }
        return r;
    }

    static EditText edit(Context c, String hintText, String value) {
        EditText e = new EditText(c);
        e.setHint(hintText);
        e.setText(value);
        e.setTextColor(TEXT);
        e.setHintTextColor(alpha(DIM, .7f));
        e.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        e.setBackground(box(c, alpha(TEAL, .05f), EDGE));
        e.setPadding(dp(c, 12), dp(c, 10), dp(c, 12), dp(c, 10));
        e.setInputType(InputType.TYPE_CLASS_TEXT);
        e.setSingleLine(true);
        return e;
    }

    /** thin progress bar (2 dp), value 0..1000 */
    static final class Bar extends View {
        private final Paint p = new Paint();
        int value, max = 1000;
        boolean indeterminate;
        private long t0 = System.nanoTime();

        Bar(Context c) {
            super(c);
        }

        void set(int v) {
            value = v;
            indeterminate = false;
            invalidate();
        }

        @Override
        protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight();
            p.setColor(alpha(TEAL, .2f));
            c.drawRect(0, 0, w, h, p);
            p.setColor(TEAL);
            if (indeterminate) {
                float ph = ((System.nanoTime() - t0) / 1.4e9f) % 1f;
                float bw = w * 0.3f, x = -bw + (w + bw) * ph;
                c.drawRect(Math.max(0, x), 0, Math.min(w, x + bw), h, p);
                postInvalidateOnAnimation();
            } else {
                c.drawRect(0, 0, w * Math.min(1f, value / (float) max), h, p);
            }
        }
    }

    static FrameLayout.LayoutParams center(int w, int h) {
        return new FrameLayout.LayoutParams(w, h, Gravity.CENTER);
    }

    static View vspace(Context c, int dp) {
        View v = new View(c);
        v.setLayoutParams(new LinearLayout.LayoutParams(1, dp(c, dp)));
        return v;
    }
}
