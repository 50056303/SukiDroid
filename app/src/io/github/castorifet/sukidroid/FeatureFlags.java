// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.Context;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;

/**
 * The firmware's feature flags the settings change: Solarium, iOS's Liquid Glass design, in
 * the SwiftUI domain (/System/Library/FeatureFlags/Domain/SwiftUI.plist). Off, iOS draws as it
 * did before it. What one does on a jailbroken iPhone with the System volume mounted writable
 * ("mount -o rw /", then Enabled false under Solarium, then a reboot); the root here is the
 * app's directory, which `fwprep featureflag` changes as it is (tools/fwprep/featureflag.go),
 * keeping the firmware's file to put back. Set before every boot, so that it holds over a
 * firmware installed again.
 */
final class FeatureFlags {
    private static final String TAG = "iDroid", PREFS = "featureflags";

    private FeatureFlags() { }

    static boolean solariumOff(Context c) {
        return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean("solarium_off", false);
    }

    static void setSolariumOff(Context c, boolean off) {
        c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean("solarium_off", off).apply();
    }

    /** The root's flags as the settings say (Kernel.boot, before ikernel). Not on the main thread. */
    static void apply(Context c, File root) {
        if (Device.current(c) != Device.PHONE || !new File(root, "sbin/launchd").exists()) return;
        boolean off = solariumOff(c);
        // A root whose file fwprep never changed is the firmware's already.
        File kept = new File(root, "System/Library/Caches/idroid/featureflags/SwiftUI.plist");
        if (!off && !kept.exists()) return;
        try {
            Fwprep.run(c, Arrays.asList("featureflag", "-root", root.getPath(), "-domain", "SwiftUI",
                    "-feature", "Solarium", "-enabled", off ? "false" : "default"), null, 30,
                    new File(root.getParentFile(), "fwprep-featureflag.log"));
        } catch (IOException e) {
            Log.w(TAG, "cannot set Solarium (files/fwprep-featureflag.log)", e);
        }
    }
}
