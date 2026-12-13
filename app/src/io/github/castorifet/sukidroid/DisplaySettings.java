// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.Context;
import android.content.SharedPreferences;
import android.hardware.display.DisplayManager;
import android.util.DisplayMetrics;
import android.view.Display;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The phone's panel as the settings make it, from the next boot: its resolution (ikernel's
 * --panel, which the framebuffer reports and the GPU's host draws, Gpu's --mode), its UI scale
 * (--display-scale: the device tree's display-scale, MobileGestalt's main-screen-scale, so
 * points are the pixels divided by it) and its refresh rate (--refresh). The default of each
 * is the firmware's own iPhone 14 (1170 x 2532 at 460 ppi, @3x) and this screen's fastest
 * rate. A watch keeps its own panel: these are the phone's alone. How the panel is shown on
 * this screen (windowed, its size there) is Android's alone, and applies at once.
 */
final class DisplaySettings {
    private static final String PREFS = "display";

    /** The resolutions offered: an iPhone's panel each, this screen's own, or the user's. */
    enum Resolution {
        NATIVE(1170, 2532, 460), MATCH(0, 0, 0), LARGE(1290, 2796, 460), MINI(1080, 2340, 476),
        LIGHT(828, 1792, 326), CUSTOM(0, 0, 0);

        final int width, height, ppi;

        Resolution(int width, int height, int ppi) {
            this.width = width;
            this.height = height;
            this.ppi = ppi;
        }
    }

    /** The UI scales offered: as the resolution goes (@2x under 1000 pixels wide), or one. */
    static final int[] SCALES = {0, 3, 2};
    /** The refresh rates offered: this screen's fastest (0), or a cap. */
    static final int[] RATES = {0, 60, 90, 120};

    static final int MIN_SIDE = 320, MAX_SIDE = 4096;
    /** The firmware's own panel, as describe says it: what a root has before any setting. */
    private static final String FIRMWARE_PANEL = "1170 × 2532 @3x";

    private DisplaySettings() { }

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static Resolution resolution(Context c) {
        try {
            return Resolution.valueOf(prefs(c).getString("resolution", Resolution.NATIVE.name()));
        } catch (IllegalArgumentException e) {
            return Resolution.NATIVE;
        }
    }

    static void setResolution(Context c, Resolution r) {
        prefs(c).edit().putString("resolution", r.name()).apply();
    }

    /** The custom resolution, width and height, portrait. */
    static int[] custom(Context c) {
        return new int[] {prefs(c).getInt("width", 1170), prefs(c).getInt("height", 2532)};
    }

    /** Takes a custom resolution, in portrait, even (as panels are), within bounds; false if not one. */
    static boolean setCustom(Context c, int width, int height) {
        int w = Math.min(width, height), h = Math.max(width, height);
        if (w < MIN_SIDE || h > MAX_SIDE) return false;
        prefs(c).edit().putInt("width", w & ~1).putInt("height", h & ~1)
                .putString("resolution", Resolution.CUSTOM.name()).apply();
        return true;
    }

    /** 0: as the resolution goes; else 2 or 3. */
    static int scaleChoice(Context c) {
        return prefs(c).getInt("scale", 0);
    }

    static void setScale(Context c, int scale) {
        prefs(c).edit().putInt("scale", scale).apply();
    }

    /**
     * How the panel is shown on this screen, which applies at once (MainActivity, PanelView):
     * on the whole of it, Android's bars hidden (the default), or windowed, between Android's
     * status and navigation bars.
     */
    static boolean windowed(Context c) {
        return Device.current(c).phone() && prefs(c).getBoolean("windowed", false);
    }

    static void setWindowed(Context c, boolean on) {
        prefs(c).edit().putBoolean("windowed", on).apply();
    }

    /** The panel's size on this screen: as large as fits, or one of this screen's pixels for each of iOS's. */
    static final int SIZE_FIT = 0, SIZE_PIXELS = -1;
    /** The sizes offered: those two, and parts of the room the panel has, in percent. */
    static final int[] SIZES = {SIZE_FIT, SIZE_PIXELS, 90, 75, 60, 50};
    /** A size of the user's, in percent of the room. */
    static final int MIN_SIZE = 20, MAX_SIZE = 100;

    /** SIZE_FIT, SIZE_PIXELS or a percentage of the room. */
    static int sizeChoice(Context c) {
        return Device.current(c).phone() ? prefs(c).getInt("size", SIZE_FIT) : SIZE_FIT;
    }

    /** Takes a size: SIZE_FIT, SIZE_PIXELS or a percentage from MIN_SIZE to MAX_SIZE; false if not one. */
    static boolean setSize(Context c, int size) {
        if (size != SIZE_FIT && size != SIZE_PIXELS && (size < MIN_SIZE || size > MAX_SIZE)) return false;
        prefs(c).edit().putInt("size", size == MAX_SIZE ? SIZE_FIT : size).apply();
        return true;
    }

    /** The part of the room the panel takes (PanelView.setSize). */
    static float sizeFraction(Context c) {
        int s = sizeChoice(c);
        return s > 0 ? s / 100f : 1f;
    }

    static boolean onePixel(Context c) {
        return sizeChoice(c) == SIZE_PIXELS;
    }

    /** Whether the panel can leave room around it on this screen: windowed, or not as large as fits. */
    static boolean confined(Context c) {
        return windowed(c) || sizeChoice(c) != SIZE_FIT;
    }

    /** 0: this screen's fastest; else the cap, in hertz. */
    static int refreshChoice(Context c) {
        return prefs(c).getInt("refresh", 0);
    }

    static void setRefresh(Context c, int hz) {
        prefs(c).edit().putInt("refresh", hz).apply();
    }

    /**
     * The panel iOS is to have, {width, height, ppi} in portrait; null where it keeps the
     * firmware's (the native resolution, or a watch).
     */
    static int[] panel(Context c) {
        if (!Device.current(c).phone()) return null;
        Resolution r = resolution(c);
        switch (r) {
            case NATIVE:
                return null;
            case MATCH: {
                DisplayMetrics m = screen(c);
                int w = Math.min(m.widthPixels, m.heightPixels) & ~1, h = Math.max(m.widthPixels, m.heightPixels) & ~1;
                int ppi = Math.round(m.xdpi);
                if (w < MIN_SIDE || h > MAX_SIDE) return null;
                return new int[] {w, h, ppi >= 200 && ppi <= 800 ? ppi : 460};
            }
            case CUSTOM: {
                int[] wh = custom(c);
                return new int[] {wh[0], wh[1], 460};
            }
            default:
                return new int[] {r.width, r.height, r.ppi};
        }
    }

    /** The UI scale iOS is to have; 0 where it keeps the firmware's (@3x). */
    static int scale(Context c) {
        if (!Device.current(c).phone()) return 0;
        int chosen = scaleChoice(c);
        int[] panel = panel(c);
        if (chosen != 0) return panel == null && chosen == 3 ? 0 : chosen;
        if (panel == null) return 0;
        return panel[0] >= 1000 ? 3 : 2;
    }

    /** What these settings give ikernel. */
    static List<String> kernelArgs(Context c) {
        List<String> args = new ArrayList<>();
        int[] p = panel(c);
        if (p != null) {
            args.add("--panel");
            args.add(p[0] + "x" + p[1] + "@" + p[2]);
        }
        int s = scale(c);
        if (s != 0) {
            args.add("--display-scale");
            args.add(String.valueOf(s));
        }
        int hz = refreshChoice(c);
        if (hz != 0) {  // after Gpu's own --refresh: ikernel takes the last
            args.add("--refresh");
            args.add(String.valueOf(Math.min(hz, fastest(c))));
        }
        return args;
    }

    /**
     * The firmware's own panel, {width, height, scale}: the iPhone 14's, or on GiOS the iPhone
     * its MobileGestalt answers as (Gestalt), whose panel fwprep gives its identity.
     */
    private static int[] firmwarePanel(Context c) {
        if (Device.current(c) == Device.GIOS) {
            Gestalt.Model m = Gestalt.current(c);
            return new int[] {m.width, m.height, m.scale};
        }
        return new int[] {Resolution.NATIVE.width, Resolution.NATIVE.height, 3};
    }

    /** The panel as the settings describe it: "1170 × 2532 @3x". */
    static String describe(Context c) {
        int[] p = panel(c), f = firmwarePanel(c);
        int s = scale(c);
        int w = p != null ? p[0] : f[0], h = p != null ? p[1] : f[1];
        return String.format(Locale.ROOT, "%d × %d @%dx", w, h, s != 0 ? s : f[2]);
    }

    /** Points across: what iOS lays out in. */
    static String points(Context c) {
        int[] p = panel(c), f = firmwarePanel(c);
        int s = scale(c);
        int w = p != null ? p[0] : f[0], h = p != null ? p[1] : f[1];
        if (s == 0) s = f[2];
        return String.format(Locale.ROOT, "%d × %d pt", w / s, h / s);
    }

    /**
     * Called before a boot: where the panel differs from the one the last boot had,
     * MobileGestalt's cache of the device's answers (main-screen-width and the rest) is put
     * aside, and the system works them out again.
     */
    static void prepare(Context c, File root) {
        String now = describe(c);
        SharedPreferences p = prefs(c);
        if (now.equals(p.getString("booted", FIRMWARE_PANEL))) return;
        File cache = new File(root, "private/var/containers/Shared/SystemGroup/"
                + "systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist");
        if (cache.exists() && !cache.delete())
            android.util.Log.w("iDroid", "cannot put MobileGestalt's cache aside: " + cache);
        p.edit().putString("booted", now).apply();
    }

    static DisplayMetrics screen(Context c) {
        DisplayMetrics m = new DisplayMetrics();
        Display d = c.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        if (d != null) d.getRealMetrics(m);
        return m;
    }

    /** This screen's fastest refresh rate, in hertz. */
    static int fastest(Context c) {
        float fastest = 60;
        Display d = c.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        if (d != null) for (Display.Mode m : d.getSupportedModes()) fastest = Math.max(fastest, m.getRefreshRate());
        return Math.round(fastest);
    }
}
