// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;

/**
 * What the panel shows while iOS is not there yet: SukiDroid's cat. Its head pops up, its
 * ears prick up, it blinks, tilts its head and sends up a heart (its nose, a heart too, beats
 * once), and then it holds still as the app's icon (tools/gen_logo.py draws the same shapes).
 *
 * The picture is a function of the time alone and is drawn in its own units: WIDTH wide,
 * its middle at x = 0, y grows downwards.
 */
final class BootAnimation {
    /** Seconds after which the story has been told; from then on the picture holds still. */
    static final float INTRO = 3.4f;
    /** The picture's width and how far it reaches above and below the origin. */
    static final float WIDTH = 210, TOP = -132, BOTTOM = 84;

    private static final int WHITE = 0xFFFFF8FB, EAR = 0xFFFFA6C9, DARK = 0xFF4A2C3D, NOSE = 0xFFE8508A,
            CHEEK = 0xFFFFC9DC, HEART = 0xFFFF7EB0;

    // The story, in seconds.
    private static final float POP = 0.6f, FADE_IN = 0.35f;           // the head pops up
    private static final float EARS = 0.45f, EARS_UP = 0.95f;         // the ears prick up
    private static final float EARS_DOWN = 28;                        // degrees, before
    private static final float[] BLINKS = {1.15f, 3.0f};
    private static final float TILT = 1.3f, TILTED = 2.1f, TILT_BY = 8;   // a tilt of the head, and back
    private static final float LOVE = 1.9f, LOVED = 3.2f;             // a heart floats up
    private static final float BEAT = 0.4f;                           // the nose's beat, as it goes

    // The shapes (tools/gen_logo.py): the head, the left ear and its pink inside (the right
    // ones are these mirrored), the eyes with their sparkles, the cheeks, the nose (a heart)
    // and the mouth.
    private static final float EAR_PIVOT_X = -60, EAR_PIVOT_Y = -60;
    private static final float EYE_X = 40, EYE_Y = 2, EYE_W = 11, EYE_H = 14;
    private static final float SPARKLE_X = 4, SPARKLE_Y = -5, SPARKLE = 3.6f;
    private static final float NOSE_Y = 28, NOSE_SIZE = 10;
    private static final float CHEEK_X = 64, CHEEK_Y = 30, CHEEK_W = 13, CHEEK_H = 8;
    private static final float MOUTH_WIDTH = 4;
    // The heart that floats up: from where, to where, how large.
    private static final float HEART_FROM = -70, HEART_TO = -175, HEART_SWAY = 10, HEART_SIZE = 24;

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path head = new Path(), ear = new Path(), inner = new Path(), heart = new Path(), mouth = new Path();

    BootAnimation() {
        head.moveTo(0, -72);
        head.cubicTo(56, -72, 100, -40, 102, 6);
        head.cubicTo(104, 52, 60, 84, 0, 84);
        head.cubicTo(-60, 84, -104, 52, -102, 6);
        head.cubicTo(-100, -40, -56, -72, 0, -72);
        head.close();
        ear.moveTo(-98, -10);
        ear.lineTo(-90, -112);
        ear.cubicTo(-89, -128, -78, -132, -68, -122);
        ear.lineTo(-24, -66);
        ear.close();
        inner.moveTo(-82, -44);
        inner.lineTo(-78, -98);
        inner.cubicTo(-77, -108, -70, -110, -64, -104);
        inner.lineTo(-40, -72);
        inner.close();
        // A heart two units wide around its middle, clockwise from the dip at the top.
        heart.moveTo(0, -0.3f);
        heart.cubicTo(-0.1f, -0.75f, -0.95f, -0.85f, -0.95f, -0.2f);
        heart.cubicTo(-0.95f, 0.25f, -0.4f, 0.5f, 0, 0.9f);
        heart.cubicTo(0.4f, 0.5f, 0.95f, 0.25f, 0.95f, -0.2f);
        heart.cubicTo(0.95f, -0.85f, 0.1f, -0.75f, 0, -0.3f);
        heart.close();
        mouth.moveTo(0, 36);
        mouth.lineTo(0, 43);
        mouth.moveTo(-15, 42);
        mouth.cubicTo(-12, 51, -3, 52, 0, 43);
        mouth.cubicTo(3, 52, 12, 51, 15, 42);
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeCap(Paint.Cap.ROUND);
        stroke.setStrokeJoin(Paint.Join.ROUND);
        stroke.setStrokeWidth(MOUTH_WIDTH);
        stroke.setColor(DARK);
    }

    /** Draws the picture at `t` seconds, its origin at (cx, cy), `unit` pixels to a unit. */
    void draw(Canvas c, float cx, float cy, float unit, float t) {
        c.save();
        c.translate(cx, cy);
        c.scale(unit, unit);

        // The heart floats up behind the head and fades.
        float love = seg(t, LOVE, LOVED);
        if (love > 0 && love < 1) {
            float alpha = smooth(seg(love, 0, 0.12f)) * (1 - smooth(seg(love, 0.55f, 1)));
            float size = HEART_SIZE * lerp(0.4f, 1, backOut(seg(t, LOVE, LOVE + 0.45f)));
            drawHeart(c, HEART_SWAY * sin(TAU * 0.75f * love), lerp(HEART_FROM, HEART_TO, cubicOut(love)), size,
                    HEART, alpha);
        }

        // The whole cat: it pops up from below, on its chin, and tilts its head there. It fades
        // in as one picture (a layer), so that its parts do not show through each other.
        int alpha = (int) (255 * smooth(seg(t, 0, FADE_IN)));
        float pop = lerp(0.5f, 1, backOut(seg(t, 0, POP)));
        int saved = alpha < 255 ? c.saveLayerAlpha(-WIDTH, TOP - 40, WIDTH, BOTTOM + 20, alpha) : c.save();
        c.scale(pop, pop, 0, BOTTOM);
        c.rotate(TILT_BY * sin(TAU / 2 * smooth(seg(t, TILT, TILTED))), 0, BOTTOM);

        float ears = EARS_DOWN * (1 - backOut(seg(t, EARS, EARS_UP)));
        for (int side = -1; side <= 1; side += 2) {
            c.save();
            c.scale(-side, 1);  // the paths are the left ear's: the left is drawn as it is, the right mirrored
            c.rotate(-ears, EAR_PIVOT_X, EAR_PIVOT_Y);
            paint(c, ear, WHITE);
            paint(c, inner, EAR);
            c.restore();
        }
        paint(c, head, WHITE);
        fill.setColor(CHEEK);
        for (int side = -1; side <= 1; side += 2)
            c.drawOval(side * CHEEK_X - CHEEK_W, CHEEK_Y - CHEEK_H, side * CHEEK_X + CHEEK_W, CHEEK_Y + CHEEK_H, fill);

        // The eyes shut for a blink, now and then.
        float blink = Float.MAX_VALUE;
        for (float at : BLINKS) blink = Math.min(blink, Math.abs(t - at));
        float open = blink < 0.08f ? Math.max(0.08f, smooth(blink / 0.08f)) : 1;
        for (int side = -1; side <= 1; side += 2) {
            float x = side * EYE_X;
            fill.setColor(DARK);
            c.drawOval(x - EYE_W, EYE_Y - EYE_H * open, x + EYE_W, EYE_Y + EYE_H * open, fill);
            if (open > 0.6f) {
                fill.setColor(WHITE);
                c.drawCircle(x + SPARKLE_X, EYE_Y + SPARKLE_Y * open, SPARKLE, fill);
            }
        }

        // The nose beats as the heart goes.
        float beat = sin(TAU / 2 * seg(t, LOVE - BEAT / 3, LOVE + BEAT * 2 / 3));
        drawHeart(c, 0, NOSE_Y, NOSE_SIZE * (1 + 0.3f * beat), NOSE, 1);
        c.drawPath(mouth, stroke);
        c.restoreToCount(saved);
        c.restore();
    }

    private void paint(Canvas c, Path p, int color) {
        fill.setColor(color);
        c.drawPath(p, fill);
    }

    private void drawHeart(Canvas c, float x, float y, float size, int color, float opacity) {
        c.save();
        c.translate(x, y);
        c.scale(size, size);
        fill.setColor(color);
        fill.setAlpha((int) (255 * opacity));
        c.drawPath(heart, fill);
        c.restore();
    }

    // ---- arithmetic ----

    private static final float TAU = (float) (2 * Math.PI);

    private static float sin(float a) {
        return (float) Math.sin(a);
    }

    private static float lerp(float a, float b, float u) {
        return a + (b - a) * u;
    }

    /** How far `t` is through [from, to], from 0 to 1. */
    private static float seg(float t, float from, float to) {
        return Math.max(0, Math.min(1, (t - from) / (to - from)));
    }

    private static float smooth(float u) {
        return u * u * (3 - 2 * u);
    }

    private static float cubicOut(float u) {
        return 1 - (1 - u) * (1 - u) * (1 - u);
    }

    /** Arrives fast, overshoots and settles. */
    private static float backOut(float u) {
        float v = u - 1;
        return 1 + v * v * (2.7f * v + 1.7f);
    }
}
