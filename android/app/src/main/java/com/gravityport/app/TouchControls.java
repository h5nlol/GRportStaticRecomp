package com.gravityport.app;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.drawable.ColorDrawable;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.widget.PopupWindow;

import java.util.ArrayList;
import java.util.List;

/**
 * Simple on-screen gamepad (PS4 / mobile layout) for phones without a controller.
 *
 * NativeActivity feeds the game from the native input queue of its own window, so the controls are separate small
 * non-focusable PopupWindows (one per control, each exactly as big as the control). Touches outside the controls
 * therefore still go to the game's window = the Vita front touch screen. Every popup gets its own pointer stream
 * (split touch), so several controls can be held at once. The controls feed the same input path as a gamepad through
 * JNI (nativeTouchButton / nativeTouchStick -> platform_android.cpp -> PlatInput).
 *
 * Layout (landscape, H = screen height): left stick bottom-left, face buttons bottom-right, camera (right) stick left of
 * them, L2/L1 and R2/R1 stacked on the screen edges below the top row (top row stays free for the FPS counter and the
 * Share Log / Recenter buttons), Select/Start small at the bottom centre, a "Cam" button (R3 = camera reset) above the right
 * stick. The screen centre is never covered. Sizes scale with the screen height and are at least 44 dp.
 */
final class TouchControls {
    /** Button ids understood by MainActivity.nativeTouchButton. */
    static final int CROSS = 0, CIRCLE = 1, SQUARE = 2, TRIANGLE = 3, L1 = 4, R1 = 5, L2 = 6, R2 = 7, START = 8, SELECT = 9, R3 = 10;

    interface Sink {
        void button(int id, boolean down);
        void stick(int which, float x, float y, boolean active);
    }

    private final Activity act;
    private final Sink sink;
    private final List<PopupWindow> popups = new ArrayList<>();
    private final List<Pad> pads = new ArrayList<>();
    private boolean shown;

    TouchControls(Activity act, Sink sink) {
        this.act = act;
        this.sink = sink;
    }

    boolean isShown() {
        return shown;
    }

    /** true if a physical gamepad / joystick is connected */
    static boolean gamepadConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null || d.isVirtual()) continue;
            int s = d.getSources();
            if ((s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
                return true;
            }
        }
        return false;
    }

    private int dp(float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, act.getResources().getDisplayMetrics()));
    }

    void show() {
        hide();
        final View decor = act.getWindow().getDecorView();
        if (decor.getWindowToken() == null || decor.getWidth() <= 0) {
            return;
        }
        final int W = decor.getWidth(), H = decor.getHeight();
        final int m = Math.max(dp(16), Math.round(0.035f * H));
        final int edge = m + Math.round(0.02f * W);          // extra horizontal margin (rounded corners / cutouts)
        final int d = Math.max(dp(44), Math.round(0.15f * H));      // round button diameter
        final int r = Math.round(d * 0.98f);                         // face-diamond radius
        final int stickD = Math.max(dp(110), Math.round(0.42f * H));
        final int stick2D = Math.max(dp(90), Math.round(0.30f * H));
        final int pillW = Math.max(dp(64), Math.round(0.26f * H)), pillH = Math.max(dp(44), Math.round(0.13f * H));

        // left stick (bottom-left)
        add(new Pad(Pad.STICK, 0, stickD), edge, H - m - stickD);
        // face buttons (bottom-right diamond)
        int cx = W - edge - r - d / 2, cy = H - m - r - d / 2;
        add(new Pad(Pad.TRIANGLE, TRIANGLE, d), cx - d / 2, cy - r - d / 2);
        add(new Pad(Pad.CROSS, CROSS, d), cx - d / 2, cy + r - d / 2);
        add(new Pad(Pad.SQUARE, SQUARE, d), cx - r - d / 2, cy - d / 2);
        add(new Pad(Pad.CIRCLE, CIRCLE, d), cx + r - d / 2, cy - d / 2);
        // right (camera) stick, left of the face buttons
        int s2x = cx - r - d / 2 - Math.round(0.03f * W) - stick2D;
        int s2y = H - m - stick2D;
        add(new Pad(Pad.STICK, 1, stick2D), s2x, s2y);
        // camera reset (R3) above the right stick
        int camD = Math.max(dp(40), Math.round(0.10f * H));
        add(new Pad(Pad.CAM, R3, camD), s2x + stick2D / 2 - camD / 2, s2y - camD - Math.round(0.02f * H));
        // shoulders: left edge L2 above L1, right edge R2 above R1 (below the top row)
        int yL2 = Math.round(0.20f * H), yL1 = yL2 + pillH + Math.round(0.02f * H);
        add(new Pad(Pad.PILL, L2, pillW, pillH, "L2"), edge, yL2);
        add(new Pad(Pad.PILL, L1, pillW, pillH, "L1"), edge, yL1);
        add(new Pad(Pad.PILL, R2, pillW, pillH, "R2"), W - edge - pillW, yL2);
        add(new Pad(Pad.PILL, R1, pillW, pillH, "R1"), W - edge - pillW, yL1);
        // select / start, small, bottom centre
        int sw = Math.max(dp(56), Math.round(0.20f * H)), sh = Math.max(dp(30), Math.round(0.085f * H));
        add(new Pad(Pad.PILL, SELECT, sw, sh, "Select"), W / 2 - Math.round(0.03f * H) - sw, H - m - sh);
        add(new Pad(Pad.PILL, START, sw, sh, "Start"), W / 2 + Math.round(0.03f * H), H - m - sh);
        shown = true;
    }

    private void add(Pad pad, int x, int y) {
        PopupWindow p = new PopupWindow(pad, pad.w, pad.h, false);
        p.setTouchable(true);
        p.setClippingEnabled(false);
        p.setOutsideTouchable(false);
        p.setSplitTouchEnabled(true);
        p.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        try {
            p.showAtLocation(act.getWindow().getDecorView(), Gravity.TOP | Gravity.START, x, y);
        } catch (RuntimeException e) {
            return;   // window gone
        }
        popups.add(p);
        pads.add(pad);
    }

    void hide() {
        for (Pad p : pads) p.release();
        for (PopupWindow p : popups) {
            try { p.dismiss(); } catch (RuntimeException ignored) { }
        }
        popups.clear();
        pads.clear();
        shown = false;
    }

    /** One control (a button or a stick) = one view in its own popup window. */
    private final class Pad extends View {
        static final int CROSS = 0, CIRCLE = 1, SQUARE = 2, TRIANGLE = 3, PILL = 4, STICK = 5, CAM = 6;
        final int kind, id, w, h;
        final String label;
        boolean down;
        float kx, ky;   // stick knob offset, -1..1
        int pointer = -1;
        final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG), text = new Paint(Paint.ANTI_ALIAS_FLAG);

        Pad(int kind, int id, int size) {
            this(kind, id, size, size, null);
        }

        Pad(int kind, int id, int w, int h, String label) {
            super(act);
            this.kind = kind;
            this.id = id;
            this.w = w;
            this.h = h;
            this.label = label;
            line.setStyle(Paint.Style.STROKE);
            line.setStrokeWidth(Math.max(2f, Math.min(w, h) * 0.04f));
            text.setColor(0xCCFFFFFF);
            text.setTextAlign(Paint.Align.CENTER);
            text.setTextSize(Math.min(w, h) * (kind == PILL ? 0.38f : 0.30f));
            text.setFakeBoldText(true);
            setMinimumWidth(w);
            setMinimumHeight(h);
        }

        @Override
        protected void onMeasure(int wm, int hm) {
            setMeasuredDimension(w, h);
        }

        int tint() {
            switch (kind) {
                case CROSS: return 0xFF6C9CFF;
                case CIRCLE: return 0xFFFF6C6C;
                case SQUARE: return 0xFFFF8FD8;
                case TRIANGLE: return 0xFF6CE0A0;
                default: return 0xFFFFFFFF;
            }
        }

        void release() {
            if (kind == STICK) {
                sink.stick(id, 0, 0, false);
                kx = ky = 0;
            } else if (down) {
                sink.button(id, false);
            }
            down = false;
            pointer = -1;
            postInvalidate();
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            int a = e.getActionMasked();
            switch (a) {
                case MotionEvent.ACTION_DOWN:
                case MotionEvent.ACTION_POINTER_DOWN:
                    if (pointer < 0) {
                        int i = e.getActionIndex();
                        pointer = e.getPointerId(i);
                        if (kind == STICK) {
                            moveStick(e.getX(i), e.getY(i));
                        } else {
                            down = true;
                            sink.button(id, true);
                            performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY);
                        }
                        invalidate();
                    }
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (kind == STICK && pointer >= 0) {
                        int i = e.findPointerIndex(pointer);
                        if (i >= 0) moveStick(e.getX(i), e.getY(i));
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_POINTER_UP:
                case MotionEvent.ACTION_CANCEL:
                    if (a == MotionEvent.ACTION_POINTER_UP && e.getPointerId(e.getActionIndex()) != pointer) return true;
                    release();
                    return true;
                default:
                    return true;
            }
        }

        private void moveStick(float x, float y) {
            float rad = w * 0.5f;
            float dx = (x - rad) / rad, dy = (y - rad) / rad;
            float m = (float) Math.hypot(dx, dy);
            if (m > 1f) { dx /= m; dy /= m; }
            kx = dx;
            ky = dy;
            sink.stick(id, dx, dy, true);
            invalidate();
        }

        @Override
        protected void onDraw(Canvas c) {
            int bg = down ? 0x99FFFFFF : 0x66000000;   // dark translucent when idle (readable on bright sky), light when pressed
            float cx = w / 2f, cy = h / 2f;
            float inset = line.getStrokeWidth();
            text.setShadowLayer(4f, 0f, 0f, 0xFF000000);
            if (kind == STICK) {
                fill.setColor(0x44000000);
                fill.setStyle(Paint.Style.FILL);
                c.drawCircle(cx, cy, w / 2f - inset, fill);
                line.setColor(0xAAFFFFFF);
                c.drawCircle(cx, cy, w / 2f - inset, line);
                float kr = w * 0.20f, tx = cx + kx * (w / 2f - kr - inset), ty = cy + ky * (w / 2f - kr - inset);
                fill.setColor(pointer >= 0 ? 0xCCFFFFFF : 0x88FFFFFF);
                c.drawCircle(tx, ty, kr, fill);
                return;
            }
            if (kind == PILL) {
                RectF rf = new RectF(inset, inset, w - inset, h - inset);
                fill.setStyle(Paint.Style.FILL);
                fill.setColor(bg);
                c.drawRoundRect(rf, h / 2f, h / 2f, fill);
                line.setColor(0xCCFFFFFF);
                c.drawRoundRect(rf, h / 2f, h / 2f, line);
                c.drawText(label, cx, cy + text.getTextSize() * 0.35f, text);
                return;
            }
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(bg);
            c.drawCircle(cx, cy, w / 2f - inset, fill);
            line.setColor(0xCCFFFFFF);
            c.drawCircle(cx, cy, w / 2f - inset, line);
            if (kind == CAM) {
                c.drawText("Cam", cx, cy + text.getTextSize() * 0.35f, text);
                return;
            }
            Paint s = new Paint(line);
            s.setColor((0xEE << 24) | (tint() & 0xFFFFFF));
            s.setShadowLayer(0f, 0f, 0f, 0);
            s.setStrokeWidth(Math.max(3f, w * 0.06f));
            float u = w * 0.20f;
            switch (kind) {
                case CROSS:
                    c.drawLine(cx - u, cy - u, cx + u, cy + u, s);
                    c.drawLine(cx - u, cy + u, cx + u, cy - u, s);
                    break;
                case CIRCLE:
                    c.drawCircle(cx, cy, u * 1.15f, s);
                    break;
                case SQUARE:
                    c.drawRect(cx - u, cy - u, cx + u, cy + u, s);
                    break;
                case TRIANGLE: {
                    Path p = new Path();
                    p.moveTo(cx, cy - u * 1.2f);
                    p.lineTo(cx + u * 1.15f, cy + u * 0.85f);
                    p.lineTo(cx - u * 1.15f, cy + u * 0.85f);
                    p.close();
                    c.drawPath(p, s);
                    break;
                }
                default:
                    break;
            }
        }
    }

    /** Registers a listener that calls r whenever a controller is plugged in / removed. */
    static InputManager.InputDeviceListener listen(Context ctx, final Runnable r) {
        InputManager im = (InputManager) ctx.getSystemService(Context.INPUT_SERVICE);
        if (im == null) return null;
        InputManager.InputDeviceListener l = new InputManager.InputDeviceListener() {
            @Override public void onInputDeviceAdded(int id) { r.run(); }
            @Override public void onInputDeviceRemoved(int id) { r.run(); }
            @Override public void onInputDeviceChanged(int id) { }
        };
        im.registerInputDeviceListener(l, new Handler(Looper.getMainLooper()));
        return l;
    }
}
