// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.Context;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * The package's fwprep (libfwprep.so, tools/fwprep) run for a change the settings make to a
 * root: the jailbreak (Jailbreak) and the firmware's feature flags (FeatureFlags). Not on
 * the main thread.
 */
final class Fwprep {
    /** Each line fwprep writes, as it writes it ("step NAME", "progress N TOTAL", ...). */
    interface Lines {
        void line(String line);
    }

    private Fwprep() { }

    static boolean available(Context c) {
        return program(c).exists();
    }

    private static File program(Context c) {
        return new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so");
    }

    /**
     * Runs fwprep with `args`, its output into `log` and, line by line, to `lines` (or none).
     * Ended after `seconds`. Throws with what fwprep said went wrong ("error ...", its last
     * line) where it fails.
     */
    static void run(Context c, List<String> args, Lines lines, long seconds, File log) throws IOException {
        File fwprep = program(c);
        if (!fwprep.exists()) throw new IOException("this build has no fwprep");
        List<String> cmd = new ArrayList<>();
        cmd.add(fwprep.getPath());
        cmd.addAll(args);
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        Thread watchdog = new Thread(() -> {
            try {
                if (!p.waitFor(seconds, java.util.concurrent.TimeUnit.SECONDS)) p.destroyForcibly();
            } catch (InterruptedException e) {
                p.destroyForcibly();
            }
        }, "fwprep watchdog");
        watchdog.start();
        String error = null, last = null;
        try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8));
             Writer w = new FileWriter(log)) {
            for (String line; (line = r.readLine()) != null; ) {
                w.write(line);
                w.write('\n');
                if (line.startsWith("error ")) error = line.substring(6);
                else if (!line.startsWith("progress ")) last = line;
                if (lines != null) lines.line(line);
            }
        }
        int status;
        try {
            status = p.waitFor();
        } catch (InterruptedException e) {
            p.destroyForcibly();
            Thread.currentThread().interrupt();
            throw new IOException("interrupted");
        }
        watchdog.interrupt();
        if (status != 0) {
            String why = error != null ? error : last != null ? last : "fwprep ended with status " + status;
            throw new IOException(why);
        }
    }

    /** The two numbers of a "progress N TOTAL" line as a percentage; -1 for another line. */
    static int percent(String line) {
        if (!line.startsWith("progress ")) return -1;
        String[] f = line.split(" ");
        try {
            long n = Long.parseLong(f[1]), total = Long.parseLong(f[2]);
            return total > 0 ? (int) Math.min(100, n * 100 / total) : -1;
        } catch (RuntimeException e) {
            return -1;
        }
    }
}
