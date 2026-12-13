// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.castorifet.sukidroid;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardCopyOption;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.UUID;

final class InstallJobs {
    private static final String STAMP = "[0-9]{8}-[0-9]{6}-[0-9]{3}";
    private static final String ID = STAMP + "-[0-9a-f-]{36}";
    final File inbox;
    private final File jobs, results, transactions;

    InstallJobs(File home) {
        inbox = new File(home, "root/private/var/mobile/Media/iDroidInbox");
        transactions = new File(home, "root/private/var/mobile/Library/iDroidInstallTransactions");
        jobs = new File(home, "root/private/var/idroid/install-jobs");
        results = new File(inbox, ".results");
    }

    static final class Job {
        final String id, name;
        String stage, detail;
        long bytes;
        Job(String id, String name) {
            this.id = id;
            this.name = name;
            stage = "queued";
            detail = "";
        }

        boolean finished() {
            switch (stage) {
                case "installed": case "restored": case "failed": case "invalid":
                case "unpack_failed": case "interrupted": case "unknown": return true;
                default: return false;
            }
        }
    }

    private static long lastId;

    static synchronized String newId() {
        // Several files of one share can be queued within a millisecond: keep the order they
        // were chosen in, above all for successive updates of the same app.
        lastId = Math.max(System.currentTimeMillis(), lastId + 1);
        return new SimpleDateFormat("yyyyMMdd-HHmmss-SSS", Locale.ROOT).format(new Date(lastId))
                + "-" + UUID.randomUUID();
    }

    private static String clean(String s) {
        if (s == null) return "";
        return s.substring(0, Math.min(s.length(), 300)).replaceAll("\\p{Cntrl}", " ");
    }

    void save(Job job, String stage, String detail) throws IOException {
        Files.createDirectories(jobs.toPath());
        job.stage = stage;
        job.detail = clean(detail);
        File tmp = new File(jobs, job.id + ".tmp");
        String value = clean(job.name) + "\n" + job.bytes + "\n" + stage + "\n" + job.detail;
        Files.deleteIfExists(tmp.toPath());
        Files.write(tmp.toPath(), value.getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.CREATE_NEW);
        Files.move(tmp.toPath(), new File(jobs, job.id).toPath(), StandardCopyOption.ATOMIC_MOVE);
    }

    // Free the unpacked files first, then record the failure: with the storage full, writing
    // the record could fail too.
    void fail(Job job, File staging, String reason) throws IOException {
        if (staging != null) deletePart(staging);
        save(job, "unpack_failed", reason);
    }

    static File payloadFile(File staging, String name) throws IOException {
        if (!name.startsWith("Payload/") || name.equals("Payload/")) return null;
        File root = new File(staging.getCanonicalFile(), "Payload");
        File file = new File(staging, name).getCanonicalFile();
        if (!file.getPath().startsWith(root.getPath() + File.separator))
            throw new IOException("Invalid IPA payload path");
        return file;
    }

    private static String read(File f) throws IOException {
        if (!Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) return "";
        byte[] buf = new byte[4096];
        int n = 0;
        try (InputStream in = Files.newInputStream(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            while (n < buf.length) {
                int i = in.read(buf, n, buf.length - n);
                if (i <= 0) break;
                n += i;
            }
        }
        return new String(buf, 0, n, StandardCharsets.UTF_8);
    }

    // Check in handoff order: the daemon creates the transaction before moving the inbox entry.
    private boolean published(String id) {
        return new File(inbox, id).isDirectory() || new File(transactions, id).isDirectory();
    }

    List<Job> list() {
        List<Job> all = new ArrayList<>();
        String[] ids = jobs.list();
        if (ids == null) return all;
        Arrays.sort(ids, Collections.reverseOrder());
        for (String id : ids) {
            if (!id.matches(ID)) continue;
            try {
                String[] row = read(new File(jobs, id)).split("\n", 4);
                if (row.length != 4) continue;
                Job j = new Job(id, row[0]);
                j.bytes = Long.parseLong(row[1]);
                j.stage = row[2];
                j.detail = row[3];
                if ("waiting".equals(j.stage)) {
                    boolean pending = new File(inbox, id + ".part").isDirectory() || published(id);
                    String[] receipt = read(new File(results, id)).split("\n", 2);
                    if (receipt.length == 2) {
                        j.stage = receipt[0];
                        j.detail = clean(receipt[1]);
                    }
                    // The guest writes the final receipt before retiring its entry.
                    if (!pending && !j.finished()) j.stage = "unknown";
                }
                all.add(j);
            } catch (IOException | NumberFormatException ignored) { }
        }
        return all;
    }

    // Run only by the one unpacking thread, between jobs. Never removes a whole entry that iOS
    // is installing or has yet to recover.
    void recover() throws IOException {
        int keep = 0;
        for (Job j : list()) {
            File part = new File(inbox, j.id + ".part");
            if ("queued".equals(j.stage) || "unpacking".equals(j.stage) ||
                    ("waiting".equals(j.stage) && part.isDirectory())) {
                if (published(j.id)) save(j, "waiting", "");
                else {
                    deletePart(part);
                    save(j, "interrupted", "");
                }
            }
            if (j.finished() && ++keep > 32 && !published(j.id)) {
                Files.deleteIfExists(new File(jobs, j.id).toPath());
                Files.deleteIfExists(new File(results, j.id).toPath());
            }
        }
        File[] files = inbox.listFiles();
        if (files != null) for (File f : files) {
            if (f.getName().matches(STAMP + "(-[0-9a-f-]{36})?\\.part") &&
                    System.currentTimeMillis() - f.lastModified() > 86400000L) deletePart(f);
        }
    }

    static void deletePart(File f) {
        if (Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            File[] children = f.listFiles();
            if (children != null) for (File ch : children) deletePart(ch);
        }
        f.delete();
    }
}
