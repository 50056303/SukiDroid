// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;

/**
 * What the panel shows while iOS is not there yet: SukiDroid's picture (the app's icon,
 * tools/gen_art.py) in a circle. It pops up, a pink ring draws itself around it, it tilts
 * its head a little and sends up hearts, and then it holds still until iOS draws.
 *
 * The picture is a function of the time alone and is drawn in its own units: WIDTH wide,
 * its middle at x = 0, y grows downwards.
 */
final class BootAnimation {
    /** Seconds after which the story has been told; from then on the picture holds still. */
    static final float INTRO = 3.4f;
    /** The picture's width and how far it reaches above and below the origin. */
    static final float WIDTH = 210, TOP = -132, BOTTOM = 84;

    private static final int RING = 0xFFFF8DB8, HEART = 0xFFFF7EB0, HEART_LIGHT = 0xFFFFB3CF;

    // The story, in seconds.
    private static final float POP = 0.6f, FADE_IN = 0.35f;           // the picture pops up
    private static final float RING_FROM = 0.4f, RING_TO = 1.3f;      // the ring draws itself around it
    private static final float TILT = 1.3f, TILTED = 2.1f, TILT_BY = 6;   // a tilt of the head, and back
    private static final float LOVE = 1.9f, LOVED = 3.2f;             // hearts float up

    // The circle: its middle and radius, and the ring's width around it.
    private static final float MIDDLE_Y = (TOP + BOTTOM) / 2, RADIUS = 100, RING_WIDTH = 7;
    // The hearts, and how they rise.
    private static final float[][] HEARTS = {  // x, delay (seconds), size, colour (0: HEART, 1: light)
            {62, 0, 24, 0}, {-48, 0.25f, 16, 1}, {20, 0.45f, 12, 1},
    };
    private static final float HEART_FROM = MIDDLE_Y - RADIUS + 20, HEART_RISE = 110, HEART_SWAY = 10;  // from behind its top

    private final Paint picture = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint ring = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path heart = new Path();
    private final boolean drawn;  // the picture could be read

    BootAnimation(Resources res) {
        Bitmap art = BitmapFactory.decodeResource(res, R.drawable.sukidroid_art);
        drawn = art != null;
        if (drawn) {
            // The square picture over the circle's square: the shader is in the picture's units.
            BitmapShader shader = new BitmapShader(art, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP);
            Matrix m = new Matrix();
            m.setScale(2 * RADIUS / art.getWidth(), 2 * RADIUS / art.getHeight());
            m.postTranslate(-RADIUS, MIDDLE_Y - RADIUS);
            shader.setLocalMatrix(m);
            picture.setShader(shader);
        }
        ring.setStyle(Paint.Style.STROKE);
        ring.setStrokeCap(Paint.Cap.ROUND);
        ring.setStrokeWidth(RING_WIDTH);
        ring.setColor(RING);
        // A heart two units wide around its middle, clockwise from the dip at the top.
        heart.moveTo(0, -0.3f);
        heart.cubicTo(-0.1f, -0.75f, -0.95f, -0.85f, -0.95f, -0.2f);
        heart.cubicTo(-0.95f, 0.25f, -0.4f, 0.5f, 0, 0.9f);
        heart.cubicTo(0.4f, 0.5f, 0.95f, 0.25f, 0.95f, -0.2f);
        heart.cubicTo(0.95f, -0.85f, 0.1f, -0.75f, 0, -0.3f);
        heart.close();
    }

    /** Draws the picture at `t` seconds, its origin at (cx, cy), `unit` pixels to a unit. */
    void draw(Canvas c, float cx, float cy, float unit, float t) {
        c.save();
        c.translate(cx, cy);
        c.scale(unit, unit);

        // The hearts float up behind the picture and fade.
        for (float[] h : HEARTS) {
            float from = LOVE + h[1], love = seg(t, from, LOVED);
            if (love <= 0 || love >= 1) continue;
            float alpha = smooth(seg(love, 0, 0.12f)) * (1 - smooth(seg(love, 0.55f, 1)));
            float size = h[2] * lerp(0.4f, 1, backOut(seg(t, from, from + 0.45f)));
            drawHeart(c, h[0] + HEART_SWAY * sin(TAU * 0.75f * love + h[1] * 4),
                    HEART_FROM - HEART_RISE * cubicOut(love), size, h[3] == 0 ? HEART : HEART_LIGHT, alpha);
        }

        // The picture pops up from below and tilts there. It fades in as one picture (a
        // layer), the ring with it.
        int alpha = (int) (255 * smooth(seg(t, 0, FADE_IN)));
        float pop = lerp(0.5f, 1, backOut(seg(t, 0, POP)));
        int saved = alpha < 255 ? c.saveLayerAlpha(-WIDTH, TOP - 40, WIDTH, BOTTOM + 20, alpha) : c.save();
        c.scale(pop, pop, 0, BOTTOM);
        c.rotate(TILT_BY * sin(TAU / 2 * smooth(seg(t, TILT, TILTED))), 0, BOTTOM);
        if (drawn) {
            c.drawCircle(0, MIDDLE_Y, RADIUS, picture);
        } else {
            fill.setColor(HEART_LIGHT);
            c.drawCircle(0, MIDDLE_Y, RADIUS, fill);
        }
        float sweep = 360 * cubicOut(seg(t, RING_FROM, RING_TO));
        if (sweep > 0) {
            float r = RADIUS + RING_WIDTH / 2;
            c.drawArc(-r, MIDDLE_Y - r, r, MIDDLE_Y + r, -90, sweep, false, ring);
        }
        c.restoreToCount(saved);
        c.restore();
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
