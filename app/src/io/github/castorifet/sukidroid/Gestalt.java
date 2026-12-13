// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;

/**
 * GiOS's MobileGestalt: the iPhone its iPad answers as, from iPhone XR to iPhone 15 Pro Max,
 * the iPhone 14 Pro Max where none was chosen. fwprep makes the root's registry and identity
 * that iPhone's (`fwprep gestalt`, tools/fwprep/gestalt.go, whose list this is: its test checks
 * the two agree), and MobileGestalt works its answers out again at the next boot. Only GiOS
 * takes one: every other device is what its firmware is.
 */
final class Gestalt {
    static final class Model {
        final String id, name;
        final int width, height, ppi, scale;

        Model(String id, String name, int width, int height, int ppi, int scale) {
            this.id = id;
            this.name = name;
            this.width = width;
            this.height = height;
            this.ppi = ppi;
            this.scale = scale;
        }
    }

    static final Model[] MODELS = {
        new Model("iPhone11,8", "iPhone XR", 828, 1792, 326, 2),
        new Model("iPhone11,2", "iPhone XS", 1125, 2436, 458, 3),
        new Model("iPhone11,6", "iPhone XS Max", 1242, 2688, 458, 3),
        new Model("iPhone12,1", "iPhone 11", 828, 1792, 326, 2),
        new Model("iPhone12,3", "iPhone 11 Pro", 1125, 2436, 458, 3),
        new Model("iPhone12,5", "iPhone 11 Pro Max", 1242, 2688, 458, 3),
        new Model("iPhone12,8", "iPhone SE (2nd generation)", 750, 1334, 326, 2),
        new Model("iPhone13,1", "iPhone 12 mini", 1080, 2340, 476, 3),
        new Model("iPhone13,2", "iPhone 12", 1170, 2532, 460, 3),
        new Model("iPhone13,3", "iPhone 12 Pro", 1170, 2532, 460, 3),
        new Model("iPhone13,4", "iPhone 12 Pro Max", 1284, 2778, 458, 3),
        new Model("iPhone14,4", "iPhone 13 mini", 1080, 2340, 476, 3),
        new Model("iPhone14,5", "iPhone 13", 1170, 2532, 460, 3),
        new Model("iPhone14,2", "iPhone 13 Pro", 1170, 2532, 460, 3),
        new Model("iPhone14,3", "iPhone 13 Pro Max", 1284, 2778, 458, 3),
        new Model("iPhone14,6", "iPhone SE (3rd generation)", 750, 1334, 326, 2),
        new Model("iPhone14,7", "iPhone 14", 1170, 2532, 460, 3),
        new Model("iPhone14,8", "iPhone 14 Plus", 1284, 2778, 458, 3),
        new Model("iPhone15,2", "iPhone 14 Pro", 1179, 2556, 460, 3),
        new Model("iPhone15,3", "iPhone 14 Pro Max", 1290, 2796, 460, 3),
        new Model("iPhone15,4", "iPhone 15", 1179, 2556, 460, 3),
        new Model("iPhone15,5", "iPhone 15 Plus", 1290, 2796, 460, 3),
        new Model("iPhone16,1", "iPhone 15 Pro", 1179, 2556, 460, 3),
        new Model("iPhone16,2", "iPhone 15 Pro Max", 1290, 2796, 460, 3),
    };

    /** The iPhone GiOS is where none was chosen (fwprep's defaultGestalt). */
    static final String DEFAULT = "iPhone15,3";

    private Gestalt() { }

    static Model model(String id) {
        for (Model m : MODELS) if (m.id.equals(id)) return m;
        return null;
    }

    /** Where GiOS's root keeps the choice (fwprep's gestaltFile, beside the registry). */
    private static File file(Context c) {
        return new File(Device.GIOS.home(c), "root/System/Library/Caches/idroid/gestalt");
    }

    /** The iPhone GiOS answers as now. */
    static Model current(Context c) {
        try {
            Model m = model(new String(Files.readAllBytes(file(c).toPath()), StandardCharsets.UTF_8).trim());
            if (m != null) return m;
        } catch (IOException e) {
            // none chosen: the default
        }
        return model(DEFAULT);
    }

    /**
     * Makes GiOS's root answer as `m` from its next boot (fwprep gestalt: the registry and
     * identity made again, MobileGestalt's cache away). On a worker thread: it takes a moment.
     */
    static void choose(Context c, Model m) throws IOException {
        File root = new File(Device.GIOS.home(c), "root");
        if (!new File(root, "System/Library/Caches/idroid/DeviceTree").exists())
            throw new IOException("GiOS is not installed");
        Fwprep.run(c, Arrays.asList("gestalt", "-root", root.getPath(), "-model", m.id), null, 60,
                new File(Device.GIOS.home(c), "gestalt.log"));
    }
}
