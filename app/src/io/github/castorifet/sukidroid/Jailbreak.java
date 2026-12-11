// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.content.Context;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * A rootful jailbreak of the phone's iOS: Procursus's bootstrap (apt, dpkg, a shell, OpenSSH,
 * sudo and the rest, https://github.com/ProcursusTeam/Procursus), downloaded from Procursus's
 * own server and unpacked into the root by `fwprep jailbreak` (tools/fwprep/jailbreak.go),
 * which keeps every file the firmware has and registers what runs at boot. At the next boot
 * iOS prepares it (its prep_bootstrap.sh), sets the password of mobile and root, and apt
 * installs the package manager chosen (Sileo or Zebra, from Procursus's repository), whose
 * app comes onto the Home Screen. iOS is powered off while the root changes. The phone's
 * alone: the bootstrap is iOS's.
 */
final class Jailbreak {
    /** The newest rootful bootstrap Procursus makes (iphoneos-arm, its 1700 suite), with OpenSSH. */
    static final String BOOTSTRAP = "https://apt.procurs.us/bootstraps/iphoneos-arm64/1700/bootstrap-ssh-iphoneos-arm.tar.zst";
    static final String DEFAULT_PASSWORD = "alpine";

    /** The package managers offered, by their packages in Procursus's repository. */
    enum Manager {
        SILEO("Sileo", "org.coolstar.sileo"), ZEBRA("Zebra", "xyz.willy.zebra"), NONE(null, null);

        final String title, pkg;

        Manager(String title, String pkg) {
            this.title = title;
            this.pkg = pkg;
        }
    }

    /** How far a step is: a string of the step's, and a percentage (-1: not known). */
    interface Progress {
        void at(int step, int percent);
    }

    private static final byte[] ZSTD_MAGIC = {0x28, (byte) 0xB5, 0x2F, (byte) 0xFD};
    private static volatile boolean busy;

    private Jailbreak() { }

    static boolean busy() {
        return busy;
    }

    private static File root(Context c) {
        return new File(Kernel.home(c), "root");
    }

    /** Whether the phone's root is jailbroken (fwprep's stamp). */
    static boolean installed(Context c) {
        return new File(root(c), "System/Library/Caches/idroid/jailbreak").exists();
    }

    /** When it was, in milliseconds; 0 if not known. */
    static long installedAt(Context c) {
        for (String line : Kernel.lines(new File(root(c), "System/Library/Caches/idroid/jailbreak"))) {
            if (!line.startsWith("installed=")) continue;
            try {
                return Long.parseLong(line.substring(10)) * 1000;
            } catch (NumberFormatException e) {
                return 0;
            }
        }
        return 0;
    }

    /** The packages waiting for the next boot to install them, or null. */
    static String pending(Context c) {
        List<String> lines = Kernel.lines(new File(root(c), "private/var/idroid/jailbreak/packages"));
        return lines.isEmpty() ? null : lines.get(0);
    }

    /** What the boots of the jailbroken system did (idroid-jbinit's log), its last 16 KiB. */
    static String log(Context c) {
        File f = new File(root(c), "private/var/idroid/jailbreak/jbinit.log");
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long from = Math.max(0, r.length() - 16384);
            r.seek(from);
            byte[] b = new byte[(int) (r.length() - from)];
            r.readFully(b);
            return new String(b, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    /**
     * Jailbreaks the phone's root: iOS powered off, the bootstrap downloaded and unpacked, and
     * the password and the package manager left for the next boot. Not on the main thread.
     */
    static void install(Context c, Manager manager, String password, Progress p) throws IOException {
        busy = true;
        try {
            check(c);
            p.at(R.string.jailbreak_step_off, -1);
            Kernel.shutdown();
            File dir = new File(c.getCacheDir(), "jailbreak");
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("no " + dir);
            File archive = new File(dir, "bootstrap-ssh-iphoneos-arm.tar.zst");
            File pw = new File(dir, "password");
            try {
                download(BOOTSTRAP, archive, percent -> p.at(R.string.jailbreak_step_download, percent));
                p.at(R.string.jailbreak_step_unpack, 0);
                List<String> args = new ArrayList<>(Arrays.asList("jailbreak", "-root", root(c).getPath(),
                        "-bootstrap", archive.getPath()));
                args.addAll(queueArgs(pw, manager, password));
                Fwprep.run(c, args, line -> {
                    int percent = Fwprep.percent(line);
                    if (percent >= 0) p.at(R.string.jailbreak_step_unpack, percent);
                }, 900, log(c, "fwprep-jailbreak.log"));
            } finally {
                pw.delete();
                archive.delete();
            }
        } finally {
            busy = false;
        }
    }

    /** Leaves a password, or a package manager to install, for the next boot of a jailbroken root. */
    static void queue(Context c, Manager manager, String password) throws IOException {
        busy = true;
        try {
            check(c);
            File pw = new File(c.getCacheDir(), "jailbreak-password");
            try {
                List<String> args = new ArrayList<>(Arrays.asList("jailbreak", "-root", root(c).getPath()));
                args.addAll(queueArgs(pw, manager, password));
                if (args.size() == 3) return;
                Fwprep.run(c, args, null, 60, log(c, "fwprep-jailbreak.log"));
            } finally {
                pw.delete();
            }
        } finally {
            busy = false;
        }
    }

    /**
     * Takes the jailbreak away (fwprep jailbreak -remove): what the bootstrap and its packages
     * added. iOS is powered off first. Not on the main thread.
     */
    static void remove(Context c, Progress p) throws IOException {
        busy = true;
        try {
            check(c);
            p.at(R.string.jailbreak_step_off, -1);
            Kernel.shutdown();
            p.at(R.string.jailbreak_step_remove, -1);
            Fwprep.run(c, Arrays.asList("jailbreak", "-root", root(c).getPath(), "-remove"), null, 600,
                    log(c, "fwprep-jailbreak.log"));
        } finally {
            busy = false;
        }
    }

    private static void check(Context c) throws IOException {
        if (Device.current(c) != Device.PHONE) throw new IOException(c.getString(R.string.jailbreak_phone_only));
        if (!Kernel.hasFirmware(c)) throw new IOException(c.getString(R.string.jailbreak_no_firmware));
        if (DownloadService.running()) throw new IOException(c.getString(R.string.settings_device_busy));
    }

    private static File log(Context c, String name) {
        return new File(Kernel.home(c), name);
    }

    /** fwprep's -password (a file of its own, removed after) and -packages for these. */
    private static List<String> queueArgs(File pw, Manager manager, String password) throws IOException {
        List<String> args = new ArrayList<>();
        if (password != null && !password.isEmpty()) {
            if (password.contains("\n")) throw new IOException("a password is one line");
            Files.write(pw.toPath(), (password + "\n").getBytes(StandardCharsets.UTF_8));
            pw.setReadable(false, false);
            pw.setReadable(true, true);
            args.add("-password");
            args.add(pw.getPath());
        }
        if (manager != null && manager.pkg != null) {
            args.add("-packages");
            args.add(manager.pkg);
        }
        return args;
    }

    interface Percent {
        void at(int percent);
    }

    /** Downloads `url` into `to` (by way of a .part file), reporting a percentage where the size is known. */
    private static void download(String url, File to, Percent p) throws IOException {
        File part = new File(to.getPath() + ".part");
        HttpURLConnection http = (HttpURLConnection) new URL(url).openConnection();
        http.setConnectTimeout(20000);
        http.setReadTimeout(30000);
        http.setInstanceFollowRedirects(true);
        http.setRequestProperty("User-Agent", "SukiDroid jailbreak");
        try {
            int code = http.getResponseCode();
            if (code != HttpURLConnection.HTTP_OK) throw new IOException(url + ": HTTP " + code);
            long total = http.getContentLengthLong();
            try (InputStream in = http.getInputStream(); OutputStream out = new FileOutputStream(part)) {
                byte[] buf = new byte[65536];
                long done = 0;
                int shown = -1;
                for (int n; (n = in.read(buf)) > 0; ) {
                    out.write(buf, 0, n);
                    done += n;
                    int percent = total > 0 ? (int) (done * 100 / total) : -1;
                    if (percent != shown) p.at(shown = percent);
                }
                if (total > 0 && done != total) throw new IOException(url + ": cut short");
            }
        } finally {
            http.disconnect();
        }
        byte[] head = new byte[4];
        try (InputStream in = new java.io.FileInputStream(part)) {
            if (in.read(head) != 4 || !Arrays.equals(head, ZSTD_MAGIC)) throw new IOException(url + ": not a .tar.zst");
        }
        if (!part.renameTo(to)) throw new IOException("cannot put " + to + " in place");
    }
}
