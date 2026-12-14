// SPDX-License-Identifier: GPL-3.0-or-later

package io.github.castorifet.sukidroid;

import android.app.Activity;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * The logs, for a problem's report: one ZIP archive, shared with what the user picks (the
 * settings' "share the logs", SettingsActivity), through LogProvider. In it: this device and
 * app (SettingsActivity.device), what files/ holds, ikernel's log and those of the GPU's host
 * and the firmware's preparation, the debugging files beside them, this app's logcat and iOS's
 * crash reports. A log is its last LOG_TAIL bytes: ikernel's grows for as long as iOS runs.
 *
 * Where a phone's iOS runs, first what each of its processes is doing (processes): a table
 * of them, and in ikernel's log where every thread of the ones a boot waits on stands (a boot
 * that stays on the Apple logo leaves no crash to read).
 */
final class LogShare {
    private static final long LOG_TAIL = 16L << 20, LOGCAT_TAIL = 4L << 20, CRASH_TAIL = 1L << 20;
    private static final int CRASH_REPORTS = 30;
    private static final String[] LOGS = {"ikernel.log", "gpu-host.log", "gpu-probe.log", "fwprep.log", "fwprep-job.log",
        "fwprep-registry.log", "fwprep-jailbreak.log", "fwprep-phoneres.log"};
    /** What a jailbroken root's boots did (idroid-jbinit's log, tools/fwprep/jailbreak.go), from the root. */
    private static final String JBINIT_LOG = "root/private/var/idroid/jailbreak/jbinit.log";
    private static final String[] SETTINGS = {"ikernel.args", "ikernel.run", "gpu-host.args"};
    private static final String[] CRASH_DIRS = {
        "root/private/var/mobile/Library/Logs/CrashReporter", "root/private/var/root/Library/Logs/CrashReporter",
    };

    private LogShare() {}

    /** Writes the archive (on a thread of the caller's: it reads megabytes) and returns it. */
    static File collect(Context c) throws IOException {
        File dir = LogProvider.dir(c);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("no " + dir);
        File[] old = dir.listFiles();
        if (old != null) for (File f : old) f.delete();  // an archive is shared once

        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
        File zip = new File(dir, "sukidroid-logs-" + stamp + ".zip");
        File home = Kernel.home(c);
        String processes = processes(c);  // before ikernel's log is read: its threads' lines go there
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            text(out, "device.txt", "Collected " + new Date() + "\n\n" + SettingsActivity.device(c) + "\n" + listing(home));
            if (processes != null) text(out, "processes.txt", processes);
            for (String name : LOGS) tail(out, name, new File(home, name), LOG_TAIL);
            for (String name : SETTINGS) tail(out, name, new File(home, name), LOG_TAIL);
            tail(out, "jbinit.log", new File(home, JBINIT_LOG), LOG_TAIL);
            logcat(out);
            for (String d : CRASH_DIRS) crashReports(out, new File(home, d));
        }
        return zip;
    }

    /** The share sheet, for an archive collect made. */
    static void share(Activity a, File zip) {
        android.net.Uri uri = LogProvider.uri(zip);
        Intent send = new Intent(Intent.ACTION_SEND)
                .setType("application/zip")
                .putExtra(Intent.EXTRA_STREAM, uri)
                .putExtra(Intent.EXTRA_SUBJECT, zip.getName())
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        send.setClipData(ClipData.newRawUri(zip.getName(), uri));  // the grant reaches the chooser's pick
        Intent chooser = Intent.createChooser(send, a.getString(R.string.settings_logs));
        // Not to iOS: InstallActivity takes ZIP files too.
        chooser.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS,
                new android.content.ComponentName[] {new android.content.ComponentName(a, InstallActivity.class)});
        a.startActivity(chooser);
    }

    /** The programs a boot that stays on the Apple logo waits in: their threads are logged. */
    private static final String[] WAITED_ON = {"SpringBoard", "backboardd", "PosterBoard", "DataMigrator", "tccd", "profiled"};
    /** A process that took this much of a processor over the sample is logged too (busy, not waiting). */
    private static final int BUSY_PERCENT = 25;
    private static final int MOST_LOGGED = 10;
    private static final long SAMPLE_MS = 1000;

    /** One of iOS's processes, as /proc/PID/stat has it. */
    private static final class Guest {
        final int pid;
        String name = "?", state = "?";
        long ticks;  // user and system, in clock ticks
        int threads;
        int percent = -1;  // of one processor over the sample

        Guest(int pid) {
            this.pid = pid;
        }

        /** Reads it again: false where it has ended. */
        boolean read() {
            String stat;
            try {
                stat = new String(java.nio.file.Files.readAllBytes(new File("/proc/" + pid + "/stat").toPath()), "UTF-8");
            } catch (IOException | RuntimeException e) {
                return false;
            }
            int open = stat.indexOf('('), close = stat.lastIndexOf(')');
            if (open < 0 || close < open) return false;
            name = stat.substring(open + 1, close);
            String[] f = stat.substring(close + 2).trim().split(" +");  // from field 3, state
            if (f.length < 18) return false;
            state = f[0];
            try {
                ticks = Long.parseLong(f[11]) + Long.parseLong(f[12]);  // utime, stime (fields 14, 15)
                threads = Integer.parseInt(f[17]);                     // num_threads (field 20)
            } catch (NumberFormatException e) {
                return false;
            }
            return true;
        }
    }

    /**
     * iOS's processes: this app's ikernel processes (Kernel.killAll's scan, which says why the
     * owner is looked at first). Each is named for its guest program, cut at 15 characters.
     */
    private static List<Guest> guests() {
        List<Guest> found = new ArrayList<>();
        File[] entries = new File("/proc").listFiles();
        if (entries == null) return found;
        int uid = android.os.Process.myUid();
        for (File e : entries) {
            int pid;
            try {
                pid = Integer.parseInt(e.getName());
                if (Os.stat(e.getPath()).st_uid != uid) continue;
                if (!Os.readlink("/proc/" + pid + "/exe").endsWith("/libikernel.so")) continue;
            } catch (NumberFormatException | ErrnoException x) {
                continue;
            }
            Guest g = new Guest(pid);
            if (g.read()) found.add(g);
        }
        return found;
    }

    /**
     * Where a phone's iOS runs: its processes, how much of a processor each took over SAMPLE_MS,
     * and their threads, as a table, with whether iOS said its Home Screen is up (HomeReady);
     * and each thread of the ones WAITED_ON names and of busy ones logs, in ikernel's log, where
     * its guest code stands (kernel/signals.h's kDumpSignal: "ikernel: thread ..." and its
     * frames' return addresses, to look up in the shared cache). Null where there is nothing to
     * say. Logs are shared when something is wrong, the Home Screen up or not (a screen that
     * stays on the Apple logo after iOS said so): the processes stand still for a second each.
     */
    private static String processes(Context c) {
        if (!Device.current(c).phone()) return null;
        List<Guest> guests = guests();
        if (guests.isEmpty()) return null;
        long ready = HomeReady.at(c);
        long began = android.os.SystemClock.uptimeMillis();
        long[] before = new long[guests.size()];
        for (int i = 0; i < guests.size(); i++) before[i] = guests.get(i).ticks;
        sleep(SAMPLE_MS);
        double hz = Os.sysconf(OsConstants._SC_CLK_TCK);
        double seconds = (android.os.SystemClock.uptimeMillis() - began) / 1000.0;
        List<Guest> logged = new ArrayList<>();
        for (int i = 0; i < guests.size(); i++) {
            Guest g = guests.get(i);
            if (!g.read()) continue;
            g.percent = (int) Math.round((g.ticks - before[i]) / hz / seconds * 100);
            if (Arrays.asList(WAITED_ON).contains(g.name)) logged.add(0, g);
            else if (g.percent >= BUSY_PERCENT) logged.add(g);
        }
        StringBuilder s = new StringBuilder(ready == 0 ? "iOS has not said its Home Screen is up.\n"
                : "iOS said its Home Screen is up " + (System.currentTimeMillis() - ready) / 1000 + " s ago.\n");
        s.append("iOS's processes (host pid, state, % of a processor over ").append(SAMPLE_MS)
                .append(" ms, processor seconds in all, threads, name):\n");
        guests.sort((x, y) -> Long.compare(y.ticks, x.ticks));
        for (Guest g : guests)
            s.append(String.format(Locale.ROOT, "%7d %s %4s %8.1f %4d  %s%n", g.pid, g.state,
                    g.percent < 0 ? "-" : g.percent + "%", g.ticks / hz, g.threads, g.name));
        s.append("\nThreads logged in ikernel.log (\"ikernel: thread\"):");
        int n = 0;
        for (Guest g : logged) {
            if (n++ == MOST_LOGGED) break;
            try {
                Os.kill(g.pid, OsConstants.SIGPWR);  // kDumpSignal (30): its threads one at a time, 20 ms apart
            } catch (ErrnoException e) {
                continue;
            }
            s.append(' ').append(g.name).append(" (").append(g.pid).append(')');
            sleep(Math.min(5000, 300 + 30L * g.threads));  // so that one process's lines are not in another's
        }
        return s.append('\n').toString();
    }

    private static void sleep(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /**
     * What files/ holds, one level down: which debugging files are there, how big things are,
     * and when each file was last written. A log is not always this boot's: gpu-probe.log is
     * written by the first-run guide alone, so after an update it is still the older version's.
     */
    private static String listing(File home) {
        StringBuilder s = new StringBuilder("files/:\n");
        File[] files = home.listFiles();
        if (files == null) return s.append("  (cannot list)\n").toString();
        Arrays.sort(files);
        SimpleDateFormat time = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT);
        for (File f : files)
            s.append("  ").append(f.getName()).append(f.isDirectory() ? "/"
                    : "  " + f.length() + " bytes  " + time.format(new Date(f.lastModified()))).append('\n');
        return s.toString();
    }

    private static void text(ZipOutputStream out, String name, String text) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(text.getBytes("UTF-8"));
        out.closeEntry();
    }

    /** A file's last bytes, with a line that says what was left out. */
    private static void tail(ZipOutputStream out, String name, File f, long max) throws IOException {
        if (!f.isFile()) return;
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long len = r.length(), from = Math.max(0, len - max);
            out.putNextEntry(new ZipEntry(name));
            if (from > 0) out.write(("[the first " + from + " of " + len + " bytes are left out]\n").getBytes("UTF-8"));
            r.seek(from);
            if (from > 0) while (r.getFilePointer() < len && r.read() != '\n') { }  // from a line's start
            byte[] buf = new byte[64 << 10];
            for (int n; (n = r.read(buf)) > 0; ) out.write(buf, 0, n);
            out.closeEntry();
        } catch (IOException e) {
            out.closeEntry();  // (one unreadable file does not spoil the rest)
        }
    }

    /** This app's own log lines (an app reads no one else's), the last LOGCAT_TAIL bytes of them. */
    private static void logcat(ZipOutputStream out) throws IOException {
        Process p;
        try {
            p = new ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start();
        } catch (IOException e) {
            text(out, "logcat.txt", "logcat did not start: " + e + "\n");
            return;
        }
        // Read it all, keeping the end: a ring of LOGCAT_TAIL bytes.
        byte[] ring = new byte[(int) LOGCAT_TAIL];
        long total = 0;
        try (InputStream in = p.getInputStream()) {
            byte[] buf = new byte[64 << 10];
            for (int n; (n = in.read(buf)) > 0; total += n)
                for (int i = 0; i < n; ) {
                    int at = (int) ((total + i) % ring.length), k = Math.min(n - i, ring.length - at);
                    System.arraycopy(buf, i, ring, at, k);
                    i += k;
                }
        } finally {
            p.destroy();
        }
        out.putNextEntry(new ZipEntry("logcat.txt"));
        if (total <= ring.length) out.write(ring, 0, (int) total);
        else {
            int at = (int) (total % ring.length);
            out.write(ring, at, ring.length - at);
            out.write(ring, 0, at);
        }
        out.closeEntry();
    }

    /** The newest of iOS's crash reports in a directory. */
    private static void crashReports(ZipOutputStream out, File dir) throws IOException {
        File[] files = dir.listFiles(File::isFile);
        if (files == null || files.length == 0) return;
        Arrays.sort(files, (x, y) -> Long.compare(y.lastModified(), x.lastModified()));
        String prefix = "crash/" + dir.getParentFile().getParentFile().getParentFile().getName() + "/";  // mobile/, root/
        for (int i = 0; i < Math.min(files.length, CRASH_REPORTS); i++)
            tail(out, prefix + files[i].getName(), files[i], CRASH_TAIL);
    }
}
