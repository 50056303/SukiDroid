// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Build;
import android.os.Bundle;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedDispatcher;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * The app's settings: what the launcher's shortcut opens (a long press on the app's icon,
 * res/xml/shortcuts.xml). Checking for a new version (UpdateCheck), the device, iOS's panel
 * (DisplaySettings), its Liquid Glass design (FeatureFlags), a jailbreak (Jailbreak), IPA
 * files to install and the installations so far (InstallActivity, InstallHistory), the
 * app's colours (Palette), reporting a problem on GitHub, about the app, and the licenses.
 * A task of its own (AndroidManifest.xml), so that opening it leaves iOS's where it is.
 */
public final class SettingsActivity extends Activity {
    private enum Page { MAIN, DISPLAY, JAILBREAK, LOG, ABOUT, LICENSES, TEXT }

    /** The colours (Palette): pink, pink in the dark, or the classic black. */
    private Palette pal;
    /** The project this app is a fork of (TRADEMARKS.md). */
    static final String UPSTREAM = "https://github.com/tiann/iDroid";
    static final String SOURCE = "https://github.com/" + UpdateCheck.REPO;

    private Page page = Page.MAIN;
    private String textAsset;  // the TEXT page's: an asset of the APK (the licenses)
    private TextView back, title;
    private LinearLayout body;
    private ScrollView scroll;
    private TextView updateDetail, logsDetail, jailbreakDetail;
    private boolean checking, collecting;
    /** What the jailbreak's work running now says (Jailbreak.busy), kept over the pages. */
    private static volatile String jailbreakStatus;

    @Override
    protected void onCreate(Bundle saved) {
        pal = Palette.apply(this);
        super.onCreate(saved);
        pal.bars(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(pal.background);
        root.setFitsSystemWindows(true);

        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(8), dp(12), dp(16), dp(4));
        back = new TextView(this);
        back.setText("‹");
        back.setTextSize(34);
        back.setTextColor(pal.accent);
        back.setPadding(dp(8), 0, dp(12), dp(4));
        back.setOnClickListener(v -> goBack());
        bar.addView(back);
        title = new TextView(this);
        title.setTextSize(28);
        title.setTextColor(pal.text);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setSingleLine();
        title.setEllipsize(TextUtils.TruncateAt.END);
        bar.addView(title);
        root.addView(bar);

        scroll = new ScrollView(this);
        body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(16), dp(8), dp(16), dp(24));
        scroll.addView(body);
        root.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(root);

        if (saved != null) {
            page = Page.valueOf(saved.getString("page", Page.MAIN.name()));
            textAsset = saved.getString("text");
        }
        if (Build.VERSION.SDK_INT >= 33) takeBack();
        render();
    }

    @Override
    @SuppressWarnings("deprecation")
    protected void onActivityResult(int request, int result, android.content.Intent data) {
        super.onActivityResult(request, result, data);
        InstallActivity.picked(this, request, result, data);  // IPA files picked (Install IPA)
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putString("page", page.name());
        out.putString("text", textAsset);
    }

    @android.annotation.TargetApi(33)
    private void takeBack() {
        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::goBack);
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {  // before Android 13
        goBack();
    }

    private void goBack() {
        switch (page) {
            case MAIN: finish(); return;
            case TEXT: go(Page.LICENSES); return;
            case LOG: go(Page.JAILBREAK); return;
            default: go(Page.MAIN);
        }
    }

    private void go(Page p) {
        page = p;
        render();
        scroll.scrollTo(0, 0);
    }

    private void render() {
        body.removeAllViews();
        updateDetail = logsDetail = jailbreakDetail = null;
        switch (page) {
            case MAIN: main(); break;
            case DISPLAY: display(); break;
            case JAILBREAK: jailbreak(); break;
            case LOG: log(); break;
            case ABOUT: about(); break;
            case LICENSES: licenses(); break;
            case TEXT: text(); break;
        }
    }

    // ---- the pages ----

    private void main() {
        title.setText(R.string.settings_title);
        LinearLayout g = group(null);
        updateDetail = row(g, getString(R.string.settings_update), getString(R.string.settings_version, version()), v -> checkUpdate());
        if (checking) updateDetail.setText(R.string.update_checking);
        g = group(getString(R.string.settings_device));
        for (Device d : Device.values()) {
            boolean now = d == Device.current(this);
            String detail = d.system + " " + d.version + (now ? " · " + getString(R.string.settings_device_current) : "");
            row(g, d.name, detail, v -> { if (!now) switchTo(d); });
        }
        if (Device.current(this) == Device.WATCH) {
            // On a wrist by default: a watch on its charger shows Nightstand mode when left alone.
            boolean on = BatteryLink.watchOnCharger(this);
            row(g, getString(R.string.settings_watch_charger),
                    getString(on ? R.string.settings_watch_charger_on : R.string.settings_watch_charger_off),
                    v -> { BatteryLink.setWatchOnCharger(this, !on); go(Page.MAIN); });
        }
        if (Device.current(this).phone()) {
            g = group(getString(R.string.settings_ios));
            row(g, getString(R.string.settings_display), DisplaySettings.describe(this) + " · " + refreshName(DisplaySettings.refreshChoice(this))
                            + " · " + windowName(),
                    v -> go(Page.DISPLAY));
            boolean off = FeatureFlags.solariumOff(this);
            toggle(g, getString(R.string.settings_solarium),
                    getString(off ? R.string.settings_solarium_off : R.string.settings_solarium_on), !off, on -> {
                        FeatureFlags.setSolariumOff(this, !on);
                        go(Page.MAIN);
                        offerRestart();
                    });
            row(g, getString(R.string.settings_jailbreak), jailbreakSummary(), v -> go(Page.JAILBREAK));
            if (Device.current(this) == Device.GIOS)  // GiOS alone answers as another iPhone
                row(g, getString(R.string.settings_gestalt), Gestalt.current(this).name, v -> chooseGestalt());
            g = group(getString(R.string.settings_apps));
            row(g, getString(R.string.ipa_pick), getString(R.string.ipa_pick_detail, Device.current(this).name),
                    v -> InstallActivity.pick(this));
            row(g, getString(R.string.ipa_history), getString(R.string.ipa_history_detail),
                    v -> { Installer.recover(this); InstallHistory.show(this); });
        }
        g = group(getString(R.string.settings_look));
        row(g, getString(R.string.settings_theme), themeName(Palette.theme(this)), v -> chooseTheme());
        g = group(null);
        row(g, getString(R.string.settings_feedback), getString(R.string.settings_feedback_detail), v -> feedback());
        logsDetail = row(g, getString(R.string.settings_logs), getString(R.string.settings_logs_detail), v -> shareLogs());
        if (collecting) logsDetail.setText(R.string.logs_collecting);
        g = group(null);
        row(g, getString(R.string.settings_about), null, v -> go(Page.ABOUT));
        row(g, getString(R.string.settings_licenses), null, v -> go(Page.LICENSES));
    }

    /**
     * Makes the app the other device: the one that runs is powered off, and the app opens
     * again as the other, at the guide's firmware step if that one has none yet. Not while a
     * firmware is downloaded or installed: that is the current device's.
     */
    private void switchTo(Device d) {
        if (DownloadService.running()) {
            android.widget.Toast.makeText(this, R.string.settings_device_busy, android.widget.Toast.LENGTH_LONG).show();
            return;
        }
        new android.app.AlertDialog.Builder(this)
                .setTitle(getString(R.string.settings_device_switch, d.fullName()))
                .setMessage(getString(R.string.settings_device_switch_detail, Device.current(this).fullName()))
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(android.R.string.ok, (dialog, which) -> {
                    final android.content.Context app = getApplicationContext();
                    new Thread(() -> {
                        Kernel.switchTo(app, d);
                        runOnUiThread(() -> {
                            startActivity(new android.content.Intent(app, MainActivity.class)
                                    .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK
                                            | android.content.Intent.FLAG_ACTIVITY_CLEAR_TASK));
                            finish();
                        });
                    }, "switch device").start();
                })
                .show();
    }

    /**
     * The phone's panel (DisplaySettings): how it shows on this screen and its size there, at
     * once; resolution, UI scale and refresh rate, from the next boot.
     */
    private void display() {
        title.setText(R.string.settings_display);
        LinearLayout g = group(getString(R.string.display_mode));
        boolean windowed = DisplaySettings.windowed(this);
        choice(g, getString(R.string.display_fullscreen), getString(R.string.display_fullscreen_detail), !windowed, v -> {
            DisplaySettings.setWindowed(this, false);
            go(Page.DISPLAY);
        });
        choice(g, getString(R.string.display_windowed), getString(R.string.display_windowed_detail), windowed, v -> {
            DisplaySettings.setWindowed(this, true);
            go(Page.DISPLAY);
        });
        g = group(getString(R.string.display_size));
        int size = DisplaySettings.sizeChoice(this);
        boolean offered = false;
        for (int choice : DisplaySettings.SIZES) {
            offered |= choice == size;
            String detail = choice == DisplaySettings.SIZE_FIT ? getString(R.string.display_size_fit_detail)
                    : choice == DisplaySettings.SIZE_PIXELS ? getString(R.string.display_size_pixels_detail) : null;
            choice(g, sizeName(choice), detail, choice == size, v -> {
                DisplaySettings.setSize(this, choice);
                go(Page.DISPLAY);
            });
        }
        choice(g, getString(R.string.display_custom), offered ? getString(R.string.display_size_custom_detail,
                DisplaySettings.MIN_SIZE, DisplaySettings.MAX_SIZE) : sizeName(size), !offered, v -> customSize());
        paragraph(getString(R.string.display_window_now));
        DisplaySettings.Resolution now = DisplaySettings.resolution(this);
        g = group(getString(R.string.display_resolution));
        android.util.DisplayMetrics m = DisplaySettings.screen(this);
        for (DisplaySettings.Resolution r : DisplaySettings.Resolution.values()) {
            String label, detail;
            switch (r) {
                case MATCH:
                    label = getString(R.string.display_match);
                    detail = Math.min(m.widthPixels, m.heightPixels) + " × " + Math.max(m.widthPixels, m.heightPixels);
                    break;
                case CUSTOM: {
                    int[] wh = DisplaySettings.custom(this);
                    label = getString(R.string.display_custom);
                    detail = now == r ? wh[0] + " × " + wh[1] : getString(R.string.display_custom_detail);
                    break;
                }
                default:
                    label = getString(resolutionName(r));
                    detail = r.width + " × " + r.height;
            }
            choice(g, label, detail, r == now, v -> {
                if (r == DisplaySettings.Resolution.CUSTOM) {
                    customResolution();
                    return;
                }
                DisplaySettings.setResolution(this, r);
                go(Page.DISPLAY);
            });
        }
        g = group(getString(R.string.display_scale));
        int scale = DisplaySettings.scaleChoice(this);
        for (int s : DisplaySettings.SCALES) {
            String label = s == 0 ? getString(R.string.display_scale_auto) : "@" + s + "x";
            int detail = s == 0 ? R.string.display_scale_auto_detail : s == 3 ? R.string.display_scale_3 : R.string.display_scale_2;
            choice(g, label, getString(detail), s == scale, v -> {
                DisplaySettings.setScale(this, s);
                go(Page.DISPLAY);
            });
        }
        g = group(getString(R.string.display_refresh));
        int fastest = DisplaySettings.fastest(this), hz = DisplaySettings.refreshChoice(this);
        for (int rate : DisplaySettings.RATES) {
            if (rate > fastest) continue;
            choice(g, refreshName(rate), rate == 0 ? getString(R.string.display_refresh_auto_detail, fastest) : null,
                    rate == hz, v -> {
                        DisplaySettings.setRefresh(this, rate);
                        go(Page.DISPLAY);
                    });
        }
        paragraph(getString(R.string.display_now, DisplaySettings.describe(this), DisplaySettings.points(this)));
        g = group(null);
        action(g, getString(R.string.restart_now), getString(R.string.restart_detail), pal.accent, v -> restartIos());
        paragraph(getString(R.string.display_warning));
    }

    private static int resolutionName(DisplaySettings.Resolution r) {
        switch (r) {
            case LARGE: return R.string.display_large;
            case MINI: return R.string.display_mini;
            case LIGHT: return R.string.display_light;
            default: return R.string.display_native;
        }
    }

    /** How the panel shows on this screen, for the settings' row: "Windowed · 75%". */
    private String windowName() {
        String mode = getString(DisplaySettings.windowed(this) ? R.string.display_windowed : R.string.display_fullscreen);
        int size = DisplaySettings.sizeChoice(this);
        return size == DisplaySettings.SIZE_FIT ? mode : mode + " · " + sizeName(size);
    }

    private String sizeName(int size) {
        if (size == DisplaySettings.SIZE_FIT) return getString(R.string.display_size_fit);
        if (size == DisplaySettings.SIZE_PIXELS) return getString(R.string.display_size_pixels);
        return String.format(java.util.Locale.ROOT, "%d%%", size);
    }

    /** A size of the user's: a percentage of the room the panel has. */
    private void customSize() {
        int size = DisplaySettings.sizeChoice(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.HORIZONTAL);
        box.setPadding(dp(24), dp(8), dp(24), 0);
        android.widget.EditText percent = number(size > 0 ? size : DisplaySettings.MAX_SIZE);
        box.addView(percent, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        TextView unit = new TextView(this);
        unit.setText(" %");
        unit.setTextSize(18);
        box.addView(unit);
        String message = getString(R.string.display_size_custom_message, DisplaySettings.MIN_SIZE, DisplaySettings.MAX_SIZE);
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.display_size)
                .setMessage(message)
                .setView(box)
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(android.R.string.ok, (d, which) -> {
                    int value;
                    try {
                        value = Integer.parseInt(percent.getText().toString().trim());
                    } catch (NumberFormatException e) {
                        value = 0;
                    }
                    if (!DisplaySettings.setSize(this, value))
                        android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_LONG).show();
                    go(Page.DISPLAY);
                })
                .show();
    }

    private String refreshName(int hz) {
        return hz == 0 ? getString(R.string.display_refresh_auto) : hz + " Hz";
    }

    private void customResolution() {
        int[] wh = DisplaySettings.custom(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.HORIZONTAL);
        box.setPadding(dp(24), dp(8), dp(24), 0);
        android.widget.EditText w = number(wh[0]), h = number(wh[1]);
        box.addView(w, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        TextView times = new TextView(this);
        times.setText(" × ");
        times.setTextSize(18);
        box.addView(times);
        box.addView(h, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.display_custom)
                .setMessage(getString(R.string.display_custom_message, DisplaySettings.MIN_SIDE, DisplaySettings.MAX_SIDE))
                .setView(box)
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(android.R.string.ok, (d, which) -> {
                    int width, height;
                    try {
                        width = Integer.parseInt(w.getText().toString().trim());
                        height = Integer.parseInt(h.getText().toString().trim());
                    } catch (NumberFormatException e) {
                        width = height = 0;
                    }
                    if (!DisplaySettings.setCustom(this, width, height))
                        android.widget.Toast.makeText(this, getString(R.string.display_custom_message,
                                DisplaySettings.MIN_SIDE, DisplaySettings.MAX_SIDE), android.widget.Toast.LENGTH_LONG).show();
                    go(Page.DISPLAY);
                })
                .show();
    }

    private android.widget.EditText number(int value) {
        android.widget.EditText e = new android.widget.EditText(this);
        e.setInputType(android.text.InputType.TYPE_CLASS_NUMBER);
        e.setText(String.valueOf(value));
        e.setGravity(Gravity.CENTER);
        e.setSelectAllOnFocus(true);
        return e;
    }

    /** A rootful jailbreak with Procursus's bootstrap (Jailbreak). */
    private void jailbreak() {
        title.setText(R.string.settings_jailbreak);
        paragraph(getString(R.string.jailbreak_intro));
        boolean installed = Jailbreak.installed(this);
        LinearLayout g = group(getString(R.string.jailbreak_status));
        jailbreakDetail = info(g, getString(R.string.jailbreak_state), jailbreakState(installed));
        if (Jailbreak.busy() && jailbreakStatus != null) {
            jailbreakDetail.setText(jailbreakStatus);
            jailbreakDetail.setTextColor(pal.accent);
        }
        info(g, getString(R.string.jailbreak_bootstrap), "Procursus · iphoneos-arm64/1700 · rootful");
        g = group(getString(R.string.jailbreak_options));
        Jailbreak.Manager manager = manager();
        row(g, getString(R.string.jailbreak_manager), managerName(manager), v -> chooseManager());
        g = group(null);
        if (!installed) {
            action(g, getString(R.string.jailbreak_install), getString(R.string.jailbreak_install_detail), pal.accent,
                    v -> confirmInstall());
        } else {
            if (manager != Jailbreak.Manager.NONE)
                action(g, getString(R.string.jailbreak_queue, manager.title), getString(R.string.jailbreak_queue_detail),
                        pal.accent, v -> queue(manager, null));
            row(g, getString(R.string.jailbreak_password), getString(R.string.jailbreak_password_detail), v -> changePassword());
            row(g, getString(R.string.jailbreak_log), getString(R.string.jailbreak_log_detail), v -> go(Page.LOG));
            action(g, getString(R.string.jailbreak_remove), getString(R.string.jailbreak_remove_detail), pal.error,
                    v -> confirmRemove());
        }
        paragraph(getString(R.string.jailbreak_ssh));
        paragraph(getString(R.string.jailbreak_warning));
    }

    private String jailbreakState(boolean installed) {
        if (!installed) return getString(R.string.jailbreak_none);
        long at = Jailbreak.installedAt(this);
        String state = getString(R.string.jailbreak_installed, at == 0 ? "?" :
                java.text.DateFormat.getDateTimeInstance(java.text.DateFormat.MEDIUM, java.text.DateFormat.SHORT)
                        .format(new java.util.Date(at)));
        String pending = Jailbreak.pending(this);
        return pending == null ? state : state + "\n" + getString(R.string.jailbreak_pending, pending);
    }

    /** On the main page: what the jailbreak is now. */
    private String jailbreakSummary() {
        if (Jailbreak.busy() && jailbreakStatus != null) return jailbreakStatus;
        return getString(Jailbreak.installed(this) ? R.string.jailbreak_summary_on : R.string.jailbreak_summary_off);
    }

    private Jailbreak.Manager manager() {
        String name = getSharedPreferences("jailbreak", MODE_PRIVATE).getString("manager", Jailbreak.Manager.SILEO.name());
        try {
            return Jailbreak.Manager.valueOf(name);
        } catch (IllegalArgumentException e) {
            return Jailbreak.Manager.SILEO;
        }
    }

    private String managerName(Jailbreak.Manager m) {
        return m.title != null ? m.title : getString(R.string.jailbreak_manager_none);
    }

    private void chooseManager() {
        Jailbreak.Manager[] all = Jailbreak.Manager.values();
        String[] names = new String[all.length];
        for (int i = 0; i < all.length; i++) names[i] = managerName(all[i]);
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.jailbreak_manager)
                .setSingleChoiceItems(names, manager().ordinal(), (d, which) -> {
                    d.dismiss();
                    getSharedPreferences("jailbreak", MODE_PRIVATE).edit().putString("manager", all[which].name()).apply();
                    go(Page.JAILBREAK);
                })
                .show();
    }

    private android.widget.EditText passwordField(String value) {
        android.widget.EditText e = new android.widget.EditText(this);
        e.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        e.setSingleLine();
        e.setText(value);
        e.setSelectAllOnFocus(true);
        return e;
    }

    private android.widget.FrameLayout padded(View v) {
        android.widget.FrameLayout f = new android.widget.FrameLayout(this);
        f.setPadding(dp(24), dp(8), dp(24), 0);
        f.addView(v);
        return f;
    }

    private boolean jailbreakIdle() {
        if (!Jailbreak.busy()) return true;
        android.widget.Toast.makeText(this, R.string.jailbreak_busy, android.widget.Toast.LENGTH_SHORT).show();
        return false;
    }

    private void confirmInstall() {
        if (!jailbreakIdle()) return;
        Jailbreak.Manager manager = manager();
        android.widget.EditText pw = passwordField(Jailbreak.DEFAULT_PASSWORD);
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.jailbreak_install_title)
                .setMessage(getString(R.string.jailbreak_install_message, managerName(manager)))
                .setView(padded(pw))
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.jailbreak_install, (d, which) -> {
                    String password = pw.getText().toString();
                    if (password.isEmpty() || password.contains("\n")) password = Jailbreak.DEFAULT_PASSWORD;
                    final String chosen = password;
                    work(R.string.jailbreak_done_title, getString(R.string.jailbreak_done, managerName(manager)),
                            (app, p) -> Jailbreak.install(app, manager, chosen, p));
                })
                .show();
    }

    private void queue(Jailbreak.Manager manager, String password) {
        if (!jailbreakIdle()) return;
        work(R.string.jailbreak_queued_title, getString(R.string.jailbreak_queued),
                (app, p) -> Jailbreak.queue(app, manager, password));
    }

    private void changePassword() {
        android.widget.EditText pw = passwordField("");
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.jailbreak_password)
                .setMessage(R.string.jailbreak_password_message)
                .setView(padded(pw))
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(android.R.string.ok, (d, which) -> {
                    String password = pw.getText().toString();
                    if (!password.isEmpty() && !password.contains("\n")) queue(null, password);
                })
                .show();
    }

    private void confirmRemove() {
        if (!jailbreakIdle()) return;
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.jailbreak_remove_title)
                .setMessage(R.string.jailbreak_remove_message)
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.jailbreak_remove, (d, which) ->
                        work(R.string.jailbreak_removed_title, getString(R.string.jailbreak_removed),
                                (app, p) -> Jailbreak.remove(app, p)))
                .show();
    }

    private interface JailbreakWork {
        void run(android.content.Context app, Jailbreak.Progress p) throws IOException;
    }

    /**
     * Runs a jailbreak's work on a thread of its own, its steps on the page as they come, then
     * says how it went, offering to start iOS where it went well.
     */
    private void work(int doneTitle, String done, JailbreakWork w) {
        final android.content.Context app = getApplicationContext();
        jailbreakStatus = getString(R.string.jailbreak_step_start);
        go(Page.JAILBREAK);
        new Thread(() -> {
            String error = null;
            try {
                w.run(app, (step, percent) -> {
                    String status = app.getString(step) + (percent >= 0 ? " " + percent + "%" : "");
                    if (status.equals(jailbreakStatus)) return;
                    jailbreakStatus = status;
                    runOnUiThread(() -> {
                        if (jailbreakDetail != null) {
                            jailbreakDetail.setText(status);
                            jailbreakDetail.setTextColor(pal.accent);
                        }
                    });
                });
            } catch (IOException | RuntimeException e) {
                error = String.valueOf(e.getMessage());
            }
            final String err = error;
            jailbreakStatus = null;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (page == Page.JAILBREAK || page == Page.MAIN) render();
                android.app.AlertDialog.Builder b = new android.app.AlertDialog.Builder(this);
                if (err != null) {
                    b.setTitle(R.string.jailbreak_failed_title).setMessage(err).setPositiveButton(android.R.string.ok, null);
                } else {
                    b.setTitle(doneTitle).setMessage(done)
                            .setNegativeButton(R.string.restart_later, null)
                            .setPositiveButton(R.string.restart_now, (d, which) -> restartIos());
                }
                b.show();
            });
        }, "jailbreak").start();
    }

    /** What the jailbroken system's boots did (idroid-jbinit's log). */
    private void log() {
        title.setText(R.string.jailbreak_log);
        String log = Jailbreak.log(this);
        TextView t = label(body, log != null && !log.isEmpty() ? log : getString(R.string.jailbreak_log_none), 12, pal.text);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
    }

    private String themeName(Palette.Theme t) {
        switch (t) {
            case PINK_DARK: return getString(R.string.theme_pink_dark);
            case CLASSIC: return getString(R.string.theme_classic);
            default: return getString(R.string.theme_pink);
        }
    }

    private void chooseTheme() {
        Palette.Theme now = Palette.theme(this);
        Palette.Theme[] all = Palette.Theme.values();
        String[] names = new String[all.length];
        for (int i = 0; i < all.length; i++) names[i] = themeName(all[i]);
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.settings_theme)
                .setSingleChoiceItems(names, now.ordinal(), (d, which) -> {
                    d.dismiss();
                    if (all[which] == now) return;
                    Palette.setTheme(this, all[which]);
                    recreate();  // the page stays (onSaveInstanceState)
                })
                .show();
    }

    /**
     * GiOS's iPhone (Gestalt): the 24 from iPhone XR to iPhone 15 Pro Max. fwprep makes the
     * root that iPhone's, which holds from iOS's next start.
     */
    private void chooseGestalt() {
        Gestalt.Model now = Gestalt.current(this);
        String[] names = new String[Gestalt.MODELS.length];
        int at = 0;
        for (int i = 0; i < names.length; i++) {
            Gestalt.Model m = Gestalt.MODELS[i];
            names[i] = m.name + "  ·  " + m.width + " × " + m.height + " @" + m.scale + "x";
            if (m == now) at = i;
        }
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.settings_gestalt)
                .setSingleChoiceItems(names, at, (d, which) -> {
                    d.dismiss();
                    Gestalt.Model m = Gestalt.MODELS[which];
                    if (m == now) return;
                    final android.content.Context app = getApplicationContext();
                    new Thread(() -> {
                        String error = null;
                        try {
                            Gestalt.choose(app, m);
                        } catch (java.io.IOException e) {
                            error = e.getMessage();
                        }
                        final String why = error;
                        runOnUiThread(() -> {
                            if (isFinishing() || isDestroyed()) return;
                            if (why != null) {
                                android.widget.Toast.makeText(this, getString(R.string.gestalt_failed, why),
                                        android.widget.Toast.LENGTH_LONG).show();
                                return;
                            }
                            go(Page.MAIN);
                            offerRestart();
                        });
                    }, "gestalt").start();
                })
                .show();
    }

    /** A setting that holds from iOS's next start: offered now. */
    private void offerRestart() {
        new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.restart_title)
                .setMessage(R.string.restart_detail)
                .setNegativeButton(R.string.restart_later, null)
                .setPositiveButton(R.string.restart_now, (d, which) -> restartIos())
                .show();
    }

    /** Powers iOS off, and opens the app again, which boots it with what the settings say now. */
    private void restartIos() {
        if (!jailbreakIdle()) return;
        final android.content.Context app = getApplicationContext();
        new Thread(() -> {
            Kernel.shutdown();
            runOnUiThread(() -> {
                startActivity(new android.content.Intent(app, MainActivity.class)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK
                                | android.content.Intent.FLAG_ACTIVITY_CLEAR_TASK));
                finish();
            });
        }, "restart").start();
    }

    private void about() {
        title.setText(R.string.settings_about);
        LinearLayout head = new LinearLayout(this);
        head.setOrientation(LinearLayout.VERTICAL);
        head.setGravity(Gravity.CENTER_HORIZONTAL);
        head.setPadding(0, dp(16), 0, dp(8));
        ImageView icon = new ImageView(this);
        icon.setImageDrawable(getApplicationInfo().loadIcon(getPackageManager()));
        head.addView(icon, new LinearLayout.LayoutParams(dp(88), dp(88)));
        TextView name = label(head, getString(R.string.app_name), 24, pal.text);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        name.setPadding(0, dp(10), 0, 0);
        name.setGravity(Gravity.CENTER_HORIZONTAL);
        label(head, getString(R.string.settings_version, version()), 14, pal.secondary).setGravity(Gravity.CENTER_HORIZONTAL);
        body.addView(head);

        paragraph(getString(R.string.about_body));
        LinearLayout g = group(null);
                row(g, getString(R.string.about_source), "github.com/" + UpdateCheck.REPO, v -> UpdateCheck.open(this, SOURCE));
        row(g, getString(R.string.about_releases), null, v -> UpdateCheck.open(this, SOURCE + "/releases"));
        row(g, getString(R.string.about_upstream), "github.com/tiann/iDroid", v -> UpdateCheck.open(this, UPSTREAM));
        paragraph(getString(R.string.about_firmware));
        paragraph(getString(R.string.about_trademark));
    }

    private void licenses() {
        title.setText(R.string.settings_licenses);
        paragraph(getString(R.string.licenses_body));
        LinearLayout g = group(null);
        row(g, getString(R.string.licenses_gpl), "GPL-3.0-or-later", v -> showText("LICENSE"));
        if (hasAsset("NOTICES.txt"))
            row(g, getString(R.string.licenses_notices), null, v -> showText("NOTICES.txt"));

        g = group(getString(R.string.licenses_components));
        row(g, "reims-vgpu", "GPL-2.0-or-later OR LGPL-3.0-or-later",
                v -> UpdateCheck.open(this, "https://github.com/steelbrain/reims-vgpu"));
        row(g, "metal2vulkan", "GPL-2.0-or-later OR LGPL-3.0-or-later",
                v -> UpdateCheck.open(this, "https://github.com/steelbrain/metal2vulkan"));
        row(g, "go-apfs", "Apache-2.0", v -> UpdateCheck.open(this, "https://github.com/blacktop/go-apfs"));
        row(g, "lzfse-cgo (LZFSE)", "MIT, BSD-3-Clause", v -> UpdateCheck.open(this, "https://github.com/blacktop/lzfse-cgo"));
        row(g, "go-plist", "BSD", v -> UpdateCheck.open(this, "https://github.com/blacktop/go-plist"));
        row(g, "golang-lru", "MPL-2.0", v -> UpdateCheck.open(this, "https://github.com/hashicorp/golang-lru"));
        row(g, "compress (zstd)", "BSD-3-Clause", v -> UpdateCheck.open(this, "https://github.com/klauspost/compress"));
        row(g, "Go", "BSD-3-Clause", v -> UpdateCheck.open(this, "https://go.dev/LICENSE"));
    }

    private void showText(String asset) {
        textAsset = asset;
        go(Page.TEXT);
    }

    private void text() {
        title.setText("LICENSE".equals(textAsset) ? R.string.licenses_gpl : R.string.licenses_notices);
        TextView t = label(body, reflow(readAsset(textAsset)), 13, pal.text);
        t.setTextIsSelectable(true);
    }

    /**
     * A license file's lines, broken for a terminal's 80 columns, made into paragraphs that the
     * screen breaks: a line goes on the one before it unless it is blank, or indented (a
     * paragraph's or a section's start), or the one before is blank or a part's heading
     * ("== name", scripts/build-apk.sh).
     */
    static String reflow(String text) {
        StringBuilder out = new StringBuilder();
        String before = "";
        for (String line : text.replace("\r\n", "\n").split("\n", -1)) {
            boolean joins = !before.trim().isEmpty() && !line.trim().isEmpty() && !line.startsWith(" ")
                    && !line.startsWith("\t") && !line.startsWith("==") && !before.startsWith("==");
            if (joins) out.append(' ').append(line.trim());
            else out.append(out.length() > 0 ? "\n" : "").append(line.trim());
            before = line;
        }
        return out.toString();
    }

    // ---- what the rows do ----

    private void checkUpdate() {
        if (checking) return;
        checking = true;
        if (updateDetail != null) {
            updateDetail.setText(R.string.update_checking);
            updateDetail.setTextColor(pal.secondary);
        }
        UpdateCheck.check(this, (newer, error) -> {
            checking = false;
            if (isFinishing() || isDestroyed()) return;
            if (updateDetail != null) {
                if (error != null) {
                    updateDetail.setText(getString(R.string.update_failed, error));
                    updateDetail.setTextColor(pal.error);
                } else if (newer == null) {
                    updateDetail.setText(getString(R.string.update_latest, version()));
                    updateDetail.setTextColor(pal.accent);
                } else {
                    updateDetail.setText(getString(R.string.update_available, newer.version));
                    updateDetail.setTextColor(pal.accent);
                }
            }
            if (newer != null) UpdateCheck.offer(this, newer, false);
        });
    }

    /** The logs in an archive (LogShare), made on a thread of its own, then the share sheet. */
    private void shareLogs() {
        if (collecting) return;
        collecting = true;
        if (logsDetail != null) {
            logsDetail.setText(R.string.logs_collecting);
            logsDetail.setTextColor(pal.secondary);
        }
        final android.content.Context app = getApplicationContext();
        new Thread(() -> {
            java.io.File zip = null;
            String error = null;
            try {
                zip = LogShare.collect(app);
            } catch (IOException | RuntimeException e) {
                error = String.valueOf(e.getMessage());
            }
            final java.io.File z = zip;
            final String err = error;
            runOnUiThread(() -> {
                collecting = false;
                if (isFinishing() || isDestroyed()) return;
                if (logsDetail != null) {
                    logsDetail.setText(z != null ? getString(R.string.settings_logs_detail) : getString(R.string.logs_failed, err));
                    logsDetail.setTextColor(z != null ? pal.secondary : pal.error);
                }
                if (z != null) LogShare.share(this, z);
            });
        }, "logs").start();
    }

    /**
     * GitHub's chooser of what to open: the bug form (ISSUE_TEMPLATE/bug.yml), or Discussions
     * for a question or an idea. Not issues/new with a text, which opens a blank issue past the
     * form. The device's facts reach the report in the logs' device.txt.
     */
    private void feedback() {
        UpdateCheck.open(this, SOURCE + "/issues/new/choose");
    }

    /** This device and app, as a Markdown list: the logs' device.txt. */
    static String device(android.content.Context c) {
        StringBuilder s = new StringBuilder();
        s.append("- SukiDroid: ").append(UpdateCheck.currentVersion(c)).append('\n');
        s.append("- Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append(" (").append(Build.DEVICE).append(")\n");
        if (Build.VERSION.SDK_INT >= 31) s.append("- SoC: ").append(Build.SOC_MANUFACTURER).append(' ').append(Build.SOC_MODEL).append('\n');
        else s.append("- Hardware: ").append(Build.HARDWARE).append('\n');
        s.append("- Android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        s.append("- ROM: ").append(Build.DISPLAY).append('\n');
        s.append("- Kernel: ").append(Setup.kernelRelease()).append('\n');
        s.append("- Memory: ").append(Setup.bytes(Setup.totalMemory(c))).append('\n');
        Setup.CpuCheck cpu = Setup.checkCpu();
        String missing = cpu.missingRequired;
        s.append("- CPU: ").append(missing == null ? "ok" : missing.isEmpty() ? "not arm64" : "missing " + missing)
                .append(cpu.emulated == null ? "" : ", in software: " + cpu.emulated).append('\n');
        s.append("- Setup: ").append(Setup.needed(c) ? "not done" : "done")
                .append(", firmware ").append(Kernel.hasFirmware(c) ? "installed" : "not installed").append('\n');
        return s.toString();
    }

    private String version() {
        return UpdateCheck.currentVersion(this);
    }

    // ---- the pieces ----

    private int dp(float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private TextView label(LinearLayout parent, CharSequence s, float sp, int color) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        t.setLineSpacing(0, 1.15f);
        parent.addView(t);
        return t;
    }

    private void paragraph(CharSequence s) {
        TextView t = label(body, s, 14, pal.secondary);
        t.setPadding(dp(4), dp(16), dp(4), 0);
    }

    /** A card of rows, with a heading above it if one is given. */
    private LinearLayout group(String heading) {
        if (heading != null) {
            TextView h = label(body, heading.toUpperCase(java.util.Locale.getDefault()), 13, pal.secondary);
            h.setPadding(dp(16), dp(24), dp(16), 0);
        }
        LinearLayout g = new LinearLayout(this);
        g.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(pal.card);
        bg.setCornerRadius(dp(pal.corner));
        g.setBackground(bg);
        g.setClipToOutline(true);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(heading != null ? 8 : 20);
        body.addView(g, lp);
        return g;
    }

    /** A row of a card: its label, a line under it if given (returned, to change), and a chevron. */
    private TextView row(LinearLayout group, String label, String detail, View.OnClickListener click) {
        Row r = row(group, label, detail, pal.text, click);
        trailing(r.view, "›", 22, pal.secondary);
        return r.detail;
    }

    /** A row that does something at once (its label in `color`), without a chevron. */
    private TextView action(LinearLayout group, String label, String detail, int color, View.OnClickListener click) {
        return row(group, label, detail, color, click).detail;
    }

    /** A row that only says (no tap). */
    private TextView info(LinearLayout group, String label, String detail) {
        Row r = row(group, label, detail, pal.text, null);
        r.view.setClickable(false);
        r.view.setBackground(null);
        return r.detail;
    }

    /** One of a card's choices: a check mark at the chosen one. */
    private void choice(LinearLayout group, String label, String detail, boolean chosen, View.OnClickListener click) {
        Row r = row(group, label, detail, pal.text, click);
        trailing(r.view, chosen ? "✓" : "", 20, pal.accent);
    }

    /** A row with a switch. */
    private void toggle(LinearLayout group, String label, String detail, boolean on,
                        java.util.function.Consumer<Boolean> changed) {
        android.widget.Switch sw = new android.widget.Switch(this);
        sw.setChecked(on);
        Row r = row(group, label, detail, pal.text, v -> sw.toggle());
        r.view.addView(sw);
        sw.setOnCheckedChangeListener((button, checked) -> changed.accept(checked));
    }

    private static final class Row {
        final LinearLayout view;
        final TextView detail;

        Row(LinearLayout view, TextView detail) {
            this.view = view;
            this.detail = detail;
        }
    }

    private Row row(LinearLayout group, String label, String detail, int color, View.OnClickListener click) {
        if (group.getChildCount() > 0) {
            View line = new View(this);
            line.setBackgroundColor(pal.line);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 1);
            lp.leftMargin = dp(16);
            group.addView(line, lp);
        }
        LinearLayout r = new LinearLayout(this);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(dp(16), dp(12), dp(12), dp(12));
        r.setMinimumHeight(dp(52));
        r.setBackground(ripple());
        r.setOnClickListener(click);
        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        label(texts, label, 17, color);
        TextView d = detail != null ? label(texts, detail, 13, pal.secondary) : null;
        r.addView(texts, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        group.addView(r);
        return new Row(r, d);
    }

    private void trailing(LinearLayout row, String mark, float sp, int color) {
        TextView t = new TextView(this);
        t.setText(mark);
        t.setTextSize(sp);
        t.setTextColor(color);
        t.setPadding(dp(8), 0, 0, dp(2));
        row.addView(t);
    }

    private Drawable ripple() {
        return new RippleDrawable(android.content.res.ColorStateList.valueOf(pal.ripple), null,
                new android.graphics.drawable.ColorDrawable(Color.WHITE));
    }

    private boolean hasAsset(String name) {
        try (InputStream in = getAssets().open(name)) {
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    private String readAsset(String name) {
        try (InputStream in = getAssets().open(name)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return out.toString("UTF-8");
        } catch (IOException e) {
            return getString(R.string.licenses_missing, name);
        }
    }
}
