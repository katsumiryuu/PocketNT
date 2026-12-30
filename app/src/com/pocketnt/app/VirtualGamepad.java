package com.pocketnt.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.widget.FrameLayout;

import java.util.function.Supplier;

/**
 * On-screen virtual XInput gamepad overlay (left analog stick, D-pad, ABXY, LB/LT, RB/RT, Back/Start).
 * Shares placement/resize mode and visibility rules with ScreenKeys.
 */
final class VirtualGamepad {
    private static final float[] SCALES = {0.82f, 1.0f, 1.22f};
    private static final float IDLE_ALPHA = 0.65f;
    private static final float DEADZONE = 0.08f;

    // XInput button bitmasks (matches Gamepads.java).
    private static final int BTN_DPAD_UP = 0x1;
    private static final int BTN_DPAD_DOWN = 0x2;
    private static final int BTN_DPAD_LEFT = 0x4;
    private static final int BTN_DPAD_RIGHT = 0x8;
    private static final int BTN_START = 0x10;
    private static final int BTN_BACK = 0x20;
    private static final int BTN_LB = 0x100;
    private static final int BTN_RB = 0x200;
    private static final int BTN_A = 0x1000;
    private static final int BTN_B = 0x2000;
    private static final int BTN_X = 0x4000;
    private static final int BTN_Y = 0x8000;

    private static final String PREF_LAYOUT = "virtual gamepad layout";

    private final FrameLayout frame;
    private final SharedPreferences prefs;
    private final float density;
    private final Supplier<Gamepads> gamepads;
    private final Cluster[] clusters;

    private boolean moving;
    private boolean connected;

    private int dpadBits, abxyBits, menuBits, shoulderBits;
    private int ltValue, rtValue;
    private int lxValue, lyValue;

    VirtualGamepad(FrameLayout frame, SharedPreferences prefs, float density, Supplier<Gamepads> gamepads) {
        this.frame = frame;
        this.prefs = prefs;
        this.density = density;
        this.gamepads = gamepads;
        Context ctx = frame.getContext();
        clusters = new Cluster[] {
                new StickCluster(ctx, "ls", 124, 124, 0.06f, 0.80f),
                new DpadCluster(ctx, "dp", 112, 112, 0.05f, 0.34f),
                new AbxyCluster(ctx, "ab", 132, 132, 0.94f, 0.80f),
                new PairCluster(ctx, "lt", 116, 48, 0.04f, 0.07f, "LT", "LB", -1, BTN_LB),
                new PairCluster(ctx, "rt", 116, 48, 0.96f, 0.07f, "RB", "RT", BTN_RB, -2),
                new PairCluster(ctx, "mn", 126, 40, 0.50f, 0.05f, "BACK", "START", BTN_BACK, BTN_START),
        };
        for (Cluster c : clusters) {
            c.setVisibility(View.GONE);
            frame.addView(c, new FrameLayout.LayoutParams(c.w(), c.h(), Gravity.LEFT | Gravity.TOP));
        }
        read();
    }

    void read() {
        String saved = prefs.getString(PREF_LAYOUT, "");
        if (!saved.isEmpty()) {
            for (String item : saved.split(";")) {
                String[] parts = item.split(":");
                if (parts.length != 4) continue;
                for (Cluster c : clusters) {
                    if (!c.id.equals(parts[0])) continue;
                    try {
                        c.placeX = clamp01(Float.parseFloat(parts[1]));
                        c.placeY = clamp01(Float.parseFloat(parts[2]));
                        c.size = Math.max(0, Math.min(SCALES.length - 1, Integer.parseInt(parts[3])));
                        ViewGroup.LayoutParams p = c.getLayoutParams();
                        p.width = c.w();
                        p.height = c.h();
                        c.setLayoutParams(p);
                    } catch (NumberFormatException ignored) {
                    }
                }
            }
        }
        place();
        color();
    }

    private void keep() {
        StringBuilder sb = new StringBuilder();
        for (Cluster c : clusters) {
            sb.append(c.id).append(':').append(c.placeX).append(':').append(c.placeY).append(':').append(c.size).append(';');
        }
        prefs.edit().putString(PREF_LAYOUT, sb.toString()).apply();
    }

    void place() {
        for (Cluster c : clusters) c.place();
    }

    void color() {
        for (Cluster c : clusters) {
            c.loadColors();
            c.setAlpha(moving || c.active() ? 1f : IDLE_ALPHA);
            c.invalidate();
        }
    }

    void match(boolean show, boolean moving, boolean keepConnected) {
        this.moving = moving;
        if (!show || moving) release();
        setConnected(keepConnected);
        for (Cluster c : clusters) {
            c.setVisibility(show ? View.VISIBLE : View.GONE);
            c.setAlpha(moving || c.active() ? 1f : IDLE_ALPHA);
            c.invalidate();
        }
    }

    void setConnected(boolean on) {
        connected = on;
        Gamepads g = gamepads.get();
        if (g != null) g.setVirtual(on);
    }

    void release() {
        boolean changed = (dpadBits | abxyBits | menuBits | shoulderBits | ltValue | rtValue | lxValue | lyValue) != 0;
        dpadBits = abxyBits = menuBits = shoulderBits = 0;
        ltValue = rtValue = 0;
        lxValue = lyValue = 0;
        for (Cluster c : clusters) {
            c.resetInput();
            c.setAlpha(moving ? 1f : IDLE_ALPHA);
            c.invalidate();
        }
        if (changed) pushState();
    }

    private void pushState() {
        if (!connected) return;
        Gamepads g = gamepads.get();
        if (g == null) return;
        int buttons = dpadBits | abxyBits | menuBits | shoulderBits;
        g.setVirtualState(buttons, ltValue, rtValue, lxValue, lyValue, 0, 0);
    }

    private int dp(float v) {
        return Math.round(v * density);
    }

    private static float clamp01(float v) {
        return Math.max(0f, Math.min(1f, v));
    }

    private static int axis(float norm) {
        return Math.max(-32768, Math.min(32767, Math.round(norm < 0 ? norm * 32768f : norm * 32767f)));
    }

    private void drawCenteredText(Canvas canvas, String text, float cx, float cy, Paint paint) {
        Paint.FontMetrics fm = paint.getFontMetrics();
        canvas.drawText(text, cx, cy - (fm.ascent + fm.descent) / 2f, paint);
    }

    private abstract class Cluster extends View {
        final String id;
        final float baseW, baseH;
        int size = 1;
        float placeX, placeY;

        int fillColor, lineColor, inkColor;
        final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Paint linePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final RectF tmpRect = new RectF();

        private float fromX, fromY, startX, startY;
        private boolean dragged;

        Cluster(Context ctx, String id, float baseW, float baseH, float defaultX, float defaultY) {
            super(ctx);
            this.id = id;
            this.baseW = baseW;
            this.baseH = baseH;
            this.placeX = defaultX;
            this.placeY = defaultY;
            setFocusable(false);
            linePaint.setStyle(Paint.Style.STROKE);
            textPaint.setTextAlign(Paint.Align.CENTER);
            textPaint.setFakeBoldText(true);
            loadColors();
        }

        void loadColors() {
            Context ctx = getContext();
            fillColor = ctx.getColor(R.color.dock);
            lineColor = ctx.getColor(R.color.dock_line);
            inkColor = ctx.getColor(R.color.dock_ink);
        }

        int w() {
            return dp(baseW * SCALES[size]);
        }

        int h() {
            return dp(baseH * SCALES[size]);
        }

        void place() {
            setX(placeX * Math.max(0, frame.getWidth() - w()));
            setY(placeY * Math.max(0, frame.getHeight() - h()));
        }

        void at(float x, float y) {
            float mw = frame.getWidth() - w(), mh = frame.getHeight() - h();
            placeX = mw <= 0 ? 0f : clamp01(x / mw);
            placeY = mh <= 0 ? 0f : clamp01(y / mh);
            place();
        }

        int strokeColor() {
            return moving ? 0xFF3B82F6 : lineColor;
        }

        float strokePx() {
            return dp(moving ? 2f : 1f);
        }

        abstract boolean active();

        abstract void resetInput();

        abstract void handleInput(MotionEvent e);

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (!moving) {
                handleInput(e);
                setAlpha(active() ? 1f : IDLE_ALPHA);
                return true;
            }
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    fromX = e.getRawX();
                    fromY = e.getRawY();
                    startX = getX();
                    startY = getY();
                    dragged = false;
                    break;
                case MotionEvent.ACTION_MOVE:
                    float dx = e.getRawX() - fromX, dy = e.getRawY() - fromY;
                    if (!dragged && Math.hypot(dx, dy) < ViewConfiguration.get(getContext()).getScaledTouchSlop()) break;
                    dragged = true;
                    at(startX + dx, startY + dy);
                    break;
                case MotionEvent.ACTION_UP:
                    if (!dragged) {
                        float cx = startX + w() / 2f, cy = startY + h() / 2f;
                        size = (size + 1) % SCALES.length;
                        ViewGroup.LayoutParams p = getLayoutParams();
                        p.width = w();
                        p.height = h();
                        setLayoutParams(p);
                        at(cx - w() / 2f, cy - h() / 2f);
                    }
                    keep();
                    break;
                case MotionEvent.ACTION_CANCEL:
                    keep();
                    break;
            }
            return true;
        }
    }

    private final class StickCluster extends Cluster {
        private int activePointer = -1;
        private float knobX, knobY;  // normalized -1..1 in screen coords (+Y down)

        StickCluster(Context ctx, String id, float baseW, float baseH, float x, float y) {
            super(ctx, id, baseW, baseH, x, y);
        }

        @Override
        boolean active() {
            return activePointer != -1;
        }

        @Override
        void resetInput() {
            activePointer = -1;
            knobX = knobY = 0f;
        }

        private void updateKnob(float x, float y) {
            float cx = getWidth() / 2f, cy = getHeight() / 2f;
            float maxR = Math.max(1f, Math.min(cx, cy) * 0.62f);
            float dx = (x - cx) / maxR, dy = (y - cy) / maxR;
            float dist = (float) Math.hypot(dx, dy);
            if (dist > 1f) {
                dx /= dist;
                dy /= dist;
                dist = 1f;
            }
            knobX = dx;
            knobY = dy;
            int nlx = 0, nly = 0;
            if (dist > DEADZONE) {
                float scaled = (dist - DEADZONE) / (1f - DEADZONE);
                nlx = axis(dx / dist * scaled);
                nly = axis(-dy / dist * scaled);  // XInput +Y is up
            }
            if (nlx != lxValue || nly != lyValue) {
                lxValue = nlx;
                lyValue = nly;
                pushState();
            }
            invalidate();
        }

        @Override
        void handleInput(MotionEvent e) {
            int action = e.getActionMasked();
            int idx = e.getActionIndex();
            switch (action) {
                case MotionEvent.ACTION_DOWN:
                case MotionEvent.ACTION_POINTER_DOWN:
                    if (activePointer == -1) {
                        activePointer = e.getPointerId(idx);
                        updateKnob(e.getX(idx), e.getY(idx));
                    }
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (activePointer != -1) {
                        int pi = e.findPointerIndex(activePointer);
                        if (pi >= 0) updateKnob(e.getX(pi), e.getY(pi));
                    }
                    break;
                case MotionEvent.ACTION_POINTER_UP:
                    if (e.getPointerId(idx) == activePointer) {
                        resetInput();
                        lxValue = lyValue = 0;
                        pushState();
                        invalidate();
                    }
                    break;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    if (activePointer != -1 || lxValue != 0 || lyValue != 0) {
                        resetInput();
                        lxValue = lyValue = 0;
                        pushState();
                        invalidate();
                    }
                    break;
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float cx = getWidth() / 2f, cy = getHeight() / 2f;
            float baseR = Math.min(cx, cy) - dp(3);
            float travelR = Math.min(cx, cy) * 0.62f;
            float knobR = baseR * 0.40f;

            fillPaint.setColor(fillColor);
            canvas.drawCircle(cx, cy, baseR, fillPaint);
            linePaint.setColor(strokeColor());
            linePaint.setStrokeWidth(strokePx());
            canvas.drawCircle(cx, cy, baseR, linePaint);

            linePaint.setColor(lineColor);
            linePaint.setStrokeWidth(dp(1));
            canvas.drawCircle(cx, cy, baseR * 0.56f, linePaint);

            float kx = cx + knobX * travelR, ky = cy + knobY * travelR;
            fillPaint.setColor(active() ? 0xFF3B82F6 : fillColor);
            canvas.drawCircle(kx, ky, knobR, fillPaint);
            linePaint.setColor(active() ? 0xFFFFFFFF : strokeColor());
            linePaint.setStrokeWidth(dp(1.5f));
            canvas.drawCircle(kx, ky, knobR, linePaint);
        }
    }

    private final class DpadCluster extends Cluster {
        private int held;

        DpadCluster(Context ctx, String id, float baseW, float baseH, float x, float y) {
            super(ctx, id, baseW, baseH, x, y);
        }

        @Override
        boolean active() {
            return held != 0;
        }

        @Override
        void resetInput() {
            held = 0;
        }

        @Override
        void handleInput(MotionEvent e) {
            int action = e.getActionMasked();
            int skip = (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) ? e.getActionIndex() : -1;
            int next = 0;
            if (action != MotionEvent.ACTION_CANCEL) {
                float cx = getWidth() / 2f, cy = getHeight() / 2f;
                float dead = Math.min(cx, cy) * 0.22f;
                for (int i = 0; i < e.getPointerCount(); i++) {
                    if (i == skip) continue;
                    float dx = e.getX(i) - cx, dy = e.getY(i) - cy;
                    if (Math.hypot(dx, dy) < dead) continue;
                    double deg = Math.toDegrees(Math.atan2(dy, dx));
                    if (deg >= -157.5 && deg <= -22.5) next |= BTN_DPAD_UP;
                    if (deg >= 22.5 && deg <= 157.5) next |= BTN_DPAD_DOWN;
                    if (deg >= 112.5 || deg <= -112.5) next |= BTN_DPAD_LEFT;
                    if (deg >= -67.5 && deg <= 67.5) next |= BTN_DPAD_RIGHT;
                }
            }
            if (next != held) {
                held = dpadBits = next;
                pushState();
                invalidate();
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth(), h = getHeight(), cx = w / 2f, cy = h / 2f;
            float arm = Math.min(w, h) * 0.30f;
            float pad = dp(2);
            float rad = dp(8);
            textPaint.setTextSize(Math.min(w, h) * 0.14f);

            drawArm(canvas, cx - arm / 2f, pad, cx + arm / 2f, cy - arm / 2f, rad, (held & BTN_DPAD_UP) != 0, "▲");
            drawArm(canvas, cx - arm / 2f, cy + arm / 2f, cx + arm / 2f, h - pad, rad, (held & BTN_DPAD_DOWN) != 0, "▼");
            drawArm(canvas, pad, cy - arm / 2f, cx - arm / 2f, cy + arm / 2f, rad, (held & BTN_DPAD_LEFT) != 0, "◀");
            drawArm(canvas, cx + arm / 2f, cy - arm / 2f, w - pad, cy + arm / 2f, rad, (held & BTN_DPAD_RIGHT) != 0, "▶");
        }

        private void drawArm(Canvas canvas, float l, float t, float r, float b, float rad, boolean down, String label) {
            tmpRect.set(l, t, r, b);
            fillPaint.setColor(down ? 0xFF3B82F6 : fillColor);
            canvas.drawRoundRect(tmpRect, rad, rad, fillPaint);
            linePaint.setColor(down ? 0xFFFFFFFF : strokeColor());
            linePaint.setStrokeWidth(strokePx());
            canvas.drawRoundRect(tmpRect, rad, rad, linePaint);
            textPaint.setColor(down ? 0xFFFFFFFF : inkColor);
            drawCenteredText(canvas, label, tmpRect.centerX(), tmpRect.centerY(), textPaint);
        }
    }

    private final class AbxyCluster extends Cluster {
        private int held;

        AbxyCluster(Context ctx, String id, float baseW, float baseH, float x, float y) {
            super(ctx, id, baseW, baseH, x, y);
        }

        @Override
        boolean active() {
            return held != 0;
        }

        @Override
        void resetInput() {
            held = 0;
        }

        private float radius() {
            return Math.min(getWidth(), getHeight()) * 0.19f;
        }

        private float offset() {
            return Math.min(getWidth(), getHeight()) * 0.29f;
        }

        @Override
        void handleInput(MotionEvent e) {
            int action = e.getActionMasked();
            int skip = (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) ? e.getActionIndex() : -1;
            int next = 0;
            if (action != MotionEvent.ACTION_CANCEL) {
                float cx = getWidth() / 2f, cy = getHeight() / 2f;
                float off = offset();
                float hitR = radius() * 1.35f;
                float[][] pts = {
                        {cx, cy - off, BTN_Y},
                        {cx - off, cy, BTN_X},
                        {cx + off, cy, BTN_B},
                        {cx, cy + off, BTN_A},
                };
                for (int i = 0; i < e.getPointerCount(); i++) {
                    if (i == skip) continue;
                    float px = e.getX(i), py = e.getY(i);
                    for (float[] pt : pts) {
                        if (Math.hypot(px - pt[0], py - pt[1]) <= hitR) next |= (int) pt[2];
                    }
                }
            }
            if (next != held) {
                held = abxyBits = next;
                pushState();
                invalidate();
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float cx = getWidth() / 2f, cy = getHeight() / 2f;
            float off = offset();
            float r = radius();
            textPaint.setTextSize(r * 0.92f);
            drawFace(canvas, cx, cy - off, r, "Y", 0xFFEAB308, (held & BTN_Y) != 0);
            drawFace(canvas, cx - off, cy, r, "X", 0xFF3B82F6, (held & BTN_X) != 0);
            drawFace(canvas, cx + off, cy, r, "B", 0xFFEF4444, (held & BTN_B) != 0);
            drawFace(canvas, cx, cy + off, r, "A", 0xFF22C55E, (held & BTN_A) != 0);
        }

        private void drawFace(Canvas canvas, float cx, float cy, float r, String label, int accent, boolean down) {
            fillPaint.setColor(down ? accent : fillColor);
            canvas.drawCircle(cx, cy, r, fillPaint);
            linePaint.setColor(moving ? 0xFF3B82F6 : accent);
            linePaint.setStrokeWidth(dp(moving ? 2f : 1.5f));
            canvas.drawCircle(cx, cy, r, linePaint);
            textPaint.setColor(down ? 0xFFFFFFFF : accent);
            drawCenteredText(canvas, label, cx, cy, textPaint);
        }
    }

    private final class PairCluster extends Cluster {
        private final String leftLabel, rightLabel;
        private final int leftBit, rightBit;  // -1 = LT, -2 = RT
        private boolean leftDown, rightDown;

        PairCluster(Context ctx, String id, float baseW, float baseH, float x, float y,
                    String leftLabel, String rightLabel, int leftBit, int rightBit) {
            super(ctx, id, baseW, baseH, x, y);
            this.leftLabel = leftLabel;
            this.rightLabel = rightLabel;
            this.leftBit = leftBit;
            this.rightBit = rightBit;
        }

        @Override
        boolean active() {
            return leftDown || rightDown;
        }

        @Override
        void resetInput() {
            leftDown = rightDown = false;
        }

        @Override
        void handleInput(MotionEvent e) {
            int action = e.getActionMasked();
            int skip = (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) ? e.getActionIndex() : -1;
            boolean nl = false, nr = false;
            if (action != MotionEvent.ACTION_CANCEL) {
                float mid = getWidth() / 2f;
                for (int i = 0; i < e.getPointerCount(); i++) {
                    if (i == skip) continue;
                    if (e.getX(i) < mid) nl = true;
                    else nr = true;
                }
            }
            if (nl != leftDown || nr != rightDown) {
                leftDown = nl;
                rightDown = nr;
                applyBit(leftBit, leftDown);
                applyBit(rightBit, rightDown);
                pushState();
                invalidate();
            }
        }

        private void applyBit(int bit, boolean down) {
            if (bit == -1) {
                ltValue = down ? 255 : 0;
            } else if (bit == -2) {
                rtValue = down ? 255 : 0;
            } else if (id.equals("mn")) {
                menuBits = down ? (menuBits | bit) : (menuBits & ~bit);
            } else {
                shoulderBits = down ? (shoulderBits | bit) : (shoulderBits & ~bit);
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth(), h = getHeight(), gap = dp(3), pad = dp(2);
            float mid = w / 2f, rad = dp(10);
            textPaint.setTextSize(Math.min(h * 0.36f, w * 0.14f));
            drawPill(canvas, pad, pad, mid - gap, h - pad, rad, leftLabel, leftDown);
            drawPill(canvas, mid + gap, pad, w - pad, h - pad, rad, rightLabel, rightDown);
        }

        private void drawPill(Canvas canvas, float l, float t, float r, float b, float rad, String label, boolean down) {
            tmpRect.set(l, t, r, b);
            fillPaint.setColor(down ? 0xFF3B82F6 : fillColor);
            canvas.drawRoundRect(tmpRect, rad, rad, fillPaint);
            linePaint.setColor(down ? 0xFFFFFFFF : strokeColor());
            linePaint.setStrokeWidth(strokePx());
            canvas.drawRoundRect(tmpRect, rad, rad, linePaint);
            textPaint.setColor(down ? 0xFFFFFFFF : inkColor);
            drawCenteredText(canvas, label, tmpRect.centerX(), tmpRect.centerY(), textPaint);
        }
    }
}
