// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.view.View;
import android.view.Window;

/**
 * The colours of the app's own screens, the first-run guide (SetupActivity) and the
 * settings (SettingsActivity): pink, the default, light and soft; pink in the dark, its
 * night-time twin (rose on a deep plum); or the classic black.
 * iOS's panel and the boot animation keep theirs. The settings choose; the activities take
 * the palette in onCreate, before their views (apply).
 */
final class Palette {
    enum Theme { PINK, PINK_DARK, CLASSIC }

    private static final String PREFS = "look", THEME = "theme";

    static final Palette PINK_PALETTE = new Palette(true,
            0xFFFFF0F6,  // background: a pale blush
            0xFFFFFFFF,  // cards
            0xFF4A2C3D,  // text: a deep plum
            0xFFA67B90,  // secondary text: mauve
            0xFFE8508A,  // accent: rose
            0xFFFFFFFF,  // on the accent
            0xFFE08A1E,  // a warning: apricot
            0xFFE0475B,  // an error: cherry
            0xFFF6D3E2,  // lines between rows
            0x33E8508A,  // a row's ripple
            0xFFFFE3EF,  // a code block's ground
            18, R.style.Pink);
    static final Palette PINK_DARK_PALETTE = new Palette(false,
            0xFF1E1219,  // background: a deep plum, near black
            0xFF2D1B25,  // cards: plum
            0xFFFCE7F0,  // text: blush
            0xFFC99AB0,  // secondary text: mauve
            0xFFFF7EB3,  // accent: a rose that shows on the dark
            0xFF2A0F1C,  // on the accent
            0xFFFFB35C,  // a warning: apricot
            0xFFFF6B7D,  // an error: cherry
            0xFF3D2733,  // lines between rows
            0x33FF7EB3,  // a row's ripple
            0xFF352230,  // a code block's ground
            18, R.style.PinkDark);
    static final Palette CLASSIC_PALETTE = new Palette(false,
            0xFF000000, 0xFF1C1C1E, 0xFFF5F5F7, 0xFF8E8E93, 0xFF3DDC84, 0xFF000000,
            0xFFFFB340, 0xFFFF453A, 0xFF38383A, 0x33FFFFFF, 0xFF1C1C1E,
            12, R.style.Classic);

    final boolean light;
    final int background, card, text, secondary, accent, onAccent, warning, error, line, ripple, code;
    /** Cards' corners, in dp: rounder in the pinks. */
    final int corner;
    /** The activity's theme (res/values/themes.xml): its dialogs, switches and fields follow. */
    final int style;

    private Palette(boolean light, int background, int card, int text, int secondary, int accent, int onAccent,
                    int warning, int error, int line, int ripple, int code, int corner, int style) {
        this.light = light;
        this.background = background;
        this.card = card;
        this.text = text;
        this.secondary = secondary;
        this.accent = accent;
        this.onAccent = onAccent;
        this.warning = warning;
        this.error = error;
        this.line = line;
        this.ripple = ripple;
        this.code = code;
        this.corner = corner;
        this.style = style;
    }

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static Theme theme(Context c) {
        try {
            return Theme.valueOf(prefs(c).getString(THEME, Theme.PINK.name()));
        } catch (IllegalArgumentException e) {
            return Theme.PINK;
        }
    }

    static void setTheme(Context c, Theme t) {
        prefs(c).edit().putString(THEME, t.name()).apply();
    }

    static Palette current(Context c) {
        switch (theme(c)) {
            case PINK_DARK: return PINK_DARK_PALETTE;
            case CLASSIC: return CLASSIC_PALETTE;
            default: return PINK_PALETTE;
        }
    }

    /**
     * The activity in this palette: its theme (before super.onCreate, so that its window and
     * dialogs take it), and the system bars of its colour, with dark icons on a light one.
     */
    static Palette apply(Activity a) {
        Palette p = current(a);
        a.setTheme(p.style);
        return p;
    }

    /** The system bars, once the activity has its window (after super.onCreate). */
    @SuppressWarnings("deprecation")
    void bars(Activity a) {
        Window w = a.getWindow();
        w.setStatusBarColor(background);
        w.setNavigationBarColor(background);
        View decor = w.getDecorView();
        int flags = decor.getSystemUiVisibility();
        int lightBars = View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR
                | (Build.VERSION.SDK_INT >= 26 ? View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR : 0);
        decor.setSystemUiVisibility(light ? flags | lightBars : flags & ~lightBars);
    }
}
