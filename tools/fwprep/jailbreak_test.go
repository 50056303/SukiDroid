// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/tar"
	"bytes"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"

	"github.com/blacktop/go-plist"
	"github.com/klauspost/compress/zstd"
)

type tarEntry struct {
	name, body, link string
	mode             int64
	kind             byte
	uid, gid         int
}

// writeBootstrap writes a .tar.zst of the entries, as Procursus's bootstraps are made.
func writeBootstrap(t *testing.T, path string, entries []tarEntry) {
	t.Helper()
	var buf bytes.Buffer
	zw, err := zstd.NewWriter(&buf)
	if err != nil {
		t.Fatal(err)
	}
	tw := tar.NewWriter(zw)
	for _, e := range entries {
		h := &tar.Header{Name: e.name, Mode: e.mode, Typeflag: e.kind, Linkname: e.link, Uid: e.uid, Gid: e.gid,
			Size: int64(len(e.body)), ModTime: time.Unix(1700000000, 0)}
		if e.kind != tar.TypeReg {
			h.Size = 0
		}
		if err := tw.WriteHeader(h); err != nil {
			t.Fatal(err)
		}
		if e.kind == tar.TypeReg {
			if _, err := tw.Write([]byte(e.body)); err != nil {
				t.Fatal(err)
			}
		}
	}
	if err := tw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, buf.Bytes(), 0o644); err != nil {
		t.Fatal(err)
	}
}

// fakeFirmwareRoot is the least of a phone's root that a jailbreak looks at.
func fakeFirmwareRoot(t *testing.T) string {
	t.Helper()
	root := t.TempDir()
	for _, d := range []string{"sbin", "usr/bin", "private/var/mobile/Media/iDroidInbox", "private/etc", "Library",
		"System/Library/xpc", "Applications"} {
		if err := os.MkdirAll(filepath.Join(root, d), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	for name, body := range map[string]string{"sbin/launchd": "launchd", "usr/bin/firmware-tool": "firmware's",
		"private/etc/resolv.conf": "firmware's"} {
		if err := os.WriteFile(filepath.Join(root, name), []byte(body), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	// iOS's root has these links, relative, as the bootstrap's paths go through them.
	for link, target := range map[string]string{"var": "private/var", "etc": "private/etc"} {
		if err := os.Symlink(target, filepath.Join(root, link)); err != nil {
			t.Fatal(err)
		}
	}
	if err := writePlist(filepath.Join(root, "System/Library/xpc/launchd.plist"), map[string]any{"LaunchDaemons": map[string]any{
		"/System/Library/LaunchDaemons/com.apple.lsd.plist": map[string]any{"Label": "com.apple.lsd"}}}); err != nil {
		t.Fatal(err)
	}
	return root
}

func readDaemons(t *testing.T, root string) map[string]any {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(root, "System/Library/xpc/launchd.plist"))
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	return doc["LaunchDaemons"].(map[string]any)
}

const sshdJob = `<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>Label</key><string>com.openssh.sshd</string>
<key>ProgramArguments</key><array><string>/bin/sh</string><string>/usr/libexec/sshd-keygen-wrapper</string></array>
</dict></plist>`

func testBootstrap() []tarEntry {
	return []tarEntry{
		{name: ".", kind: tar.TypeDir, mode: 0o755},
		{name: "./.procursus_strapped", kind: tar.TypeReg, mode: 0o644},
		{name: "./bin", kind: tar.TypeDir, mode: 0o755},
		{name: "./bin/sh", kind: tar.TypeReg, mode: 0o755, body: "#!sh"},
		{name: "./usr", kind: tar.TypeDir, mode: 0o755},
		{name: "./usr/bin", kind: tar.TypeDir, mode: 0o755},
		{name: "./usr/bin/firmware-tool", kind: tar.TypeReg, mode: 0o755, body: "procursus's"},
		{name: "./usr/bin/sudo", kind: tar.TypeReg, mode: 0o4755, body: "sudo"},
		{name: "./usr/bin/sh-link", kind: tar.TypeSymlink, link: "/bin/sh"},
		{name: "./usr/bin/sudoedit", kind: tar.TypeLink, link: "./usr/bin/sudo"},
		{name: "./Library", kind: tar.TypeDir, mode: 0o775, gid: 80},
		{name: "./Library/LaunchDaemons", kind: tar.TypeDir, mode: 0o755},
		{name: "./Library/LaunchDaemons/com.openssh.sshd.plist", kind: tar.TypeReg, mode: 0o644, body: sshdJob},
		{name: "./Library/dpkg", kind: tar.TypeDir, mode: 0o755},
		{name: "./Library/dpkg/info", kind: tar.TypeDir, mode: 0o755},
		{name: "./Library/dpkg/status", kind: tar.TypeReg, mode: 0o644, body: "Package: base\n"},
		{name: "./private/etc/resolv.conf", kind: tar.TypeReg, mode: 0o644, body: "procursus's"},
		{name: "./private/etc/sudoers", kind: tar.TypeReg, mode: 0o440, body: "root ALL=(ALL) ALL"},
		{name: "./private/var/empty", kind: tar.TypeDir, mode: 0o755, gid: 3},
		{name: "./var/lib/apt/lists/x", kind: tar.TypeReg, mode: 0o644, body: "a file whose directories the archive does not give"},
		// What would leave the root: through ".." and through an absolute link.
		{name: "../escape", kind: tar.TypeReg, mode: 0o644, body: "kept inside"},
		{name: "./out", kind: tar.TypeSymlink, link: "/private/var/tmp-out"},
		{name: "./out/inside", kind: tar.TypeReg, mode: 0o644, body: "in the root's own /private/var/tmp-out"},
		{name: "./prep_bootstrap.sh", kind: tar.TypeReg, mode: 0o755, body: "#!/bin/sh\n"},
	}
}

func TestJailbreakInstallAndRemove(t *testing.T) {
	root := fakeFirmwareRoot(t)
	if _, exact := created(filepath.Join(root, "usr/bin/firmware-tool")); !exact {
		// Without birth times a file the firmware has and a package names reads as new
		// (its change time), and the removal takes it: what this checks cannot be told.
		t.Skip("the file system keeps no birth times")
	}
	// The firmware's files come at least a second before the jailbreak (the stamp's unit).
	time.Sleep(1100 * time.Millisecond)
	archive := filepath.Join(t.TempDir(), "bootstrap-ssh-iphoneos-arm.tar.zst")
	writeBootstrap(t, archive, testBootstrap())
	pw := filepath.Join(t.TempDir(), "pw")
	if err := os.WriteFile(pw, []byte("alpine\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := installJailbreak(root, archive, pw, "org.coolstar.sileo uikittools"); err != nil {
		t.Fatal(err)
	}
	read := func(rel string) string {
		b, err := os.ReadFile(filepath.Join(root, rel))
		if err != nil {
			t.Fatalf("%s: %v", rel, err)
		}
		return string(b)
	}
	// The firmware's files stay; the bootstrap's come where there were none.
	if got := read("usr/bin/firmware-tool"); got != "firmware's" {
		t.Errorf("firmware's file replaced: %q", got)
	}
	if got := read("private/etc/resolv.conf"); got != "firmware's" {
		t.Errorf("firmware's resolv.conf replaced: %q", got)
	}
	if got := read("bin/sh"); got != "#!sh" {
		t.Errorf("bin/sh = %q", got)
	}
	if got := read("private/var/lib/apt/lists/x"); !strings.HasPrefix(got, "a file") {
		t.Errorf("through /var: %q", got)
	}
	if got := read("escape"); got != "kept inside" {
		t.Errorf("../escape = %q", got)
	}
	if got := read("private/var/tmp-out/inside"); !strings.HasPrefix(got, "in the root's own") {
		t.Errorf("through an absolute link: %q", got)
	}
	if fi, err := os.Stat(filepath.Join(root, "usr/bin/sudo")); err != nil || fi.Mode()&os.ModeSetuid == 0 {
		t.Errorf("sudo is not set-user-ID: %v %v", fi.Mode(), err)
	}
	if l, err := os.Readlink(filepath.Join(root, "usr/bin/sh-link")); err != nil || l != "/bin/sh" {
		t.Errorf("link = %q, %v", l, err)
	}
	a, _ := os.Stat(filepath.Join(root, "usr/bin/sudo"))
	b, _ := os.Stat(filepath.Join(root, "usr/bin/sudoedit"))
	if !os.SameFile(a, b) {
		t.Error("sudoedit is not a hard link of sudo")
	}
	// Owned by the app's user, readable by it; the guest's mode beside it.
	if fi, _ := os.Stat(filepath.Join(root, "private/etc/sudoers")); fi.Mode().Perm() != 0o640 {
		t.Errorf("sudoers on this machine: %v", fi.Mode())
	}
	if got := read(jailbreakQueue + "/password"); got != "alpine\n" {
		t.Errorf("password = %q", got)
	}
	if got := read(jailbreakQueue + "/packages"); got != "org.coolstar.sileo uikittools\n" {
		t.Errorf("packages = %q", got)
	}
	// A root prepared before scripts ran prepares again, once; a login shell an earlier
	// iDroid made dash is zsh again; the UTF-8 locales take iOS's LC_CTYPE; and libkrw0's
	// missing plugin does not stop apt.
	for _, want := range []string{"prepared-2", "debianutils.postinst configure", "for p in apt dash zsh bash vi", "chsh -s /usr/bin/zsh root", "shell-2", `chsh -s /usr/bin/zsh "$u"`, "ln -sf ../UTF-8/LC_CTYPE", "install -y -f $(cat", "mend\n", "Reverse Provides:"} {
		if !strings.Contains(read(jbinitPath), want) {
			t.Errorf("idroid-jbinit lacks %q", want)
		}
	}
	if !strings.Contains(read(jbinitPath), "prep_bootstrap.sh") {
		t.Error("no jbinit")
	}
	if !jailbroken(root) {
		t.Fatal("no stamp")
	}
	lds := readDaemons(t, root)
	if !reflect.DeepEqual(lds[jailbreakJobKey], jailbreakJob()) {
		t.Errorf("jailbreak job = %#v", lds[jailbreakJobKey])
	}
	ssh, _ := lds[jailbreakJobPrefix+"com.openssh.sshd.plist"].(map[string]any)
	if ssh["Label"] != "com.openssh.sshd" {
		t.Errorf("sshd job = %#v", ssh)
	}
	if lds["/System/Library/LaunchDaemons/com.apple.lsd.plist"] == nil {
		t.Error("the firmware's job is gone")
	}

	// Asked again (packages more): the bootstrap is not unpacked again.
	if err := os.Remove(filepath.Join(root, "prep_bootstrap.sh")); err != nil {
		t.Fatal(err)
	}
	if err := installJailbreak(root, archive, "", "xyz.willy.zebra uikittools"); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(root, "prep_bootstrap.sh")); err == nil {
		t.Error("the bootstrap was unpacked again")
	}
	if got := read(jailbreakQueue + "/packages"); got != "org.coolstar.sileo uikittools xyz.willy.zebra\n" {
		t.Errorf("packages = %q", got)
	}
	if err := queueJailbreak(root, "", "rm -rf /"); err == nil {
		t.Error("a package named \"-rf\" was taken")
	}

	// A package installed later: dpkg lists its files, and the firmware's file it names too.
	if err := os.MkdirAll(filepath.Join(root, "Applications/Sileo.app"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, "Applications/Sileo.app/Sileo"), []byte("x"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, "Library/LaunchDaemons/later.plist"), []byte(sshdJob), 0o644); err != nil {
		t.Fatal(err)
	}
	list := "/.\n/Applications\n/Applications/Sileo.app\n/Applications/Sileo.app/Sileo\n/usr/bin/firmware-tool\n"
	if err := os.WriteFile(filepath.Join(root, "Library/dpkg/info/org.coolstar.sileo.list"), []byte(list), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := removeJailbreak(root); err != nil {
		t.Fatal(err)
	}
	for _, gone := range []string{"bin/sh", "usr/bin/sudo", "usr/bin/sh-link", "Library/dpkg", "Library/LaunchDaemons",
		"private/etc/sudoers", "private/var/lib", "Applications/Sileo.app", "prep_bootstrap.sh", ".procursus_strapped",
		jbinitPath, jailbreakStamp, jailbreakManifest, jailbreakQueue, "escape", "out"} {
		if _, err := os.Lstat(filepath.Join(root, gone)); err == nil {
			t.Errorf("%s is still there", gone)
		}
	}
	for _, kept := range []string{"usr/bin/firmware-tool", "private/etc/resolv.conf", "sbin/launchd", "Library",
		"Applications", "usr/bin", "var", "etc", "private/var/mobile"} {
		if _, err := os.Lstat(filepath.Join(root, kept)); err != nil {
			t.Errorf("the firmware's %s is gone", kept)
		}
	}
	if _, err := os.Stat(filepath.Join(root, rebuildSystemApps)); err != nil {
		t.Error("idroid-installd is not asked to register /Applications again")
	}
	lds = readDaemons(t, root)
	for key := range lds {
		if key != "/System/Library/LaunchDaemons/com.apple.lsd.plist" && key != installerJobKey {
			t.Errorf("job %s is still there", key)
		}
	}
}

func TestJailbreakKeepsGuestOwners(t *testing.T) {
	root := fakeFirmwareRoot(t)
	probe := filepath.Join(root, "probe")
	if err := os.WriteFile(probe, nil, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := setXattr(probe, "user.idroid.test", []byte{1}); err != nil {
		t.Skip("no extended attributes here:", err)
	}
	if _, err := getXattrForTest(probe, "user.idroid.test"); err != nil {
		t.Skip("no extended attributes here:", err)
	}
	archive := filepath.Join(t.TempDir(), "b.tar.zst")
	writeBootstrap(t, archive, testBootstrap())
	if err := installJailbreak(root, archive, "", ""); err != nil {
		t.Fatal(err)
	}
	if v, err := getXattrForTest(filepath.Join(root, "private/etc/sudoers"), "user.idroid.mode"); err != nil ||
		!bytes.Equal(v, []byte{0o440 & 0xff, 0o440 >> 8}) {
		t.Errorf("sudoers' guest mode = %v, %v", v, err)
	}
	if v, err := getXattrForTest(filepath.Join(root, "private/var/empty"), "user.idroid.owner"); err != nil ||
		!bytes.Equal(v, []byte{0, 0, 0, 0, 3, 0, 0, 0}) {
		t.Errorf("/var/empty's owner = %v, %v", v, err)
	}
	// /usr is the System volume's to ikernel: nothing of a guest's is kept there.
	if _, err := getXattrForTest(filepath.Join(root, "usr/bin/sudo"), "user.idroid.mode"); err == nil {
		t.Error("a guest mode under /usr")
	}
}

// Procursus's /bin/sh is an absolute link (to /usr/bin/dash): the jailbreak's job goes in where
// the root has what it names, whatever this machine has there (an Android device has no
// /usr/bin/dash, and the job never went in there).
func TestJailbreakJobThroughTheRootsLinks(t *testing.T) {
	root := fakeFirmwareRoot(t)
	const shell = "/usr/bin/idroid-test-shell-only-in-the-root"
	if _, err := os.Lstat(shell); err == nil {
		t.Skip(shell + " exists on this machine")
	}
	var entries []tarEntry
	for _, e := range testBootstrap() {
		if e.name == "./bin/sh" {
			e = tarEntry{name: "./bin/sh", kind: tar.TypeSymlink, link: shell}
		}
		entries = append(entries, e)
	}
	entries = append(entries, tarEntry{name: "." + shell, kind: tar.TypeReg, mode: 0o755, body: "dash"})
	archive := filepath.Join(t.TempDir(), "bootstrap-ssh-iphoneos-arm.tar.zst")
	writeBootstrap(t, archive, entries)
	if err := installJailbreak(root, archive, "", "org.coolstar.sileo"); err != nil {
		t.Fatal(err)
	}
	if lds := readDaemons(t, root); !reflect.DeepEqual(lds[jailbreakJobKey], jailbreakJob()) {
		t.Fatalf("jailbreak job = %#v", lds[jailbreakJobKey])
	}
}

// A root jailbroken by an older fwprep gets this one's idroid-jbinit from `fwprep job` (the
// app installs only when asked); one never jailbroken gets none.
func TestJobRefreshesJbinit(t *testing.T) {
	root := fakeFirmwareRoot(t)
	if err := ensureOwnJobs(root); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(root, jbinitPath)); err == nil {
		t.Fatal("idroid-jbinit on a root not jailbroken")
	}
	archive := filepath.Join(t.TempDir(), "bootstrap-ssh-iphoneos-arm.tar.zst")
	writeBootstrap(t, archive, testBootstrap())
	if err := installJailbreak(root, archive, "", "org.coolstar.sileo"); err != nil {
		t.Fatal(err)
	}
	jbinit := filepath.Join(root, jbinitPath)
	if err := os.WriteFile(jbinit, []byte("#!/bin/sh\necho an older one\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := ensureOwnJobs(root); err != nil {
		t.Fatal(err)
	}
	b, err := os.ReadFile(jbinit)
	if err != nil || string(b) != jbinitScript {
		t.Fatalf("idroid-jbinit = %.40q, %v", b, err)
	}
	if fi, err := os.Stat(jbinit); err != nil || fi.Mode().Perm() != 0o755 {
		t.Errorf("idroid-jbinit mode: %v %v", fi.Mode(), err)
	}
}

func TestGuestExists(t *testing.T) {
	root := t.TempDir()
	for _, d := range []string{"usr/bin", "private/var"} {
		if err := os.MkdirAll(filepath.Join(root, d), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(root, "usr/bin/dash"), []byte("dash"), 0o755); err != nil {
		t.Fatal(err)
	}
	for link, target := range map[string]string{
		"bin":              "usr/bin",       // relative, to a directory
		"usr/bin/sh":       "/usr/bin/dash", // absolute: the root's
		"usr/bin/sh2":      "sh",            // a link to a link, relative
		"usr/bin/gone":     "/nowhere",      // absolute, to nothing in the root
		"usr/bin/hostonly": "/proc/self",    // absolute, to what this machine has and the root has not
		"var":              "/private/var",
		"loop":             "loop",
	} {
		if err := os.Symlink(target, filepath.Join(root, link)); err != nil {
			t.Fatal(err)
		}
	}
	for rel, want := range map[string]bool{
		"usr/bin/dash": true, "bin/sh": true, "usr/bin/sh2": true, "bin/sh2": true, "var": true,
		"usr/bin/gone": false, "usr/bin/hostonly": false, "loop": false, "usr/bin/none": false,
	} {
		if got := guestExists(root, rel); got != want {
			t.Errorf("guestExists(%q) = %v, want %v", rel, got, want)
		}
	}
}

// A cache an older fwprep made keyed the jailbreak's jobs by their /Library paths, which iOS
// 26's launchd never started (sshd's): they are keyed under jailbreakJobPrefix now.
func TestJailbreakJobsLeaveLibraryKeys(t *testing.T) {
	root := fakeFirmwareRoot(t)
	archive := filepath.Join(t.TempDir(), "bootstrap-ssh-iphoneos-arm.tar.zst")
	writeBootstrap(t, archive, testBootstrap())
	if err := installJailbreak(root, archive, "", ""); err != nil {
		t.Fatal(err)
	}
	const legacy = "/Library/LaunchDaemons/com.openssh.sshd.plist"
	key := jailbreakJobPrefix + "com.openssh.sshd.plist"
	if !strings.HasPrefix(key, "/System/Library/LaunchDaemons/") {
		t.Fatalf("the jailbreak's jobs are keyed %s", key)
	}
	lds := readDaemons(t, root)
	lds[legacy] = lds[key]
	delete(lds, key)
	if err := writePlist(filepath.Join(root, "System/Library/xpc/launchd.plist"), map[string]any{"LaunchDaemons": lds}); err != nil {
		t.Fatal(err)
	}
	if err := ensureOwnJobs(root); err != nil {
		t.Fatal(err)
	}
	lds = readDaemons(t, root)
	if lds[legacy] != nil {
		t.Error("the job keyed by its /Library path is still there")
	}
	if job, _ := lds[key].(map[string]any); job["Label"] != "com.openssh.sshd" {
		t.Errorf("sshd job = %#v", lds[key])
	}
}
