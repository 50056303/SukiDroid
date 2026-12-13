// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/tar"
	"bufio"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/klauspost/compress/zstd"
)

// A rootful jailbreak of the root: Procursus's bootstrap
// (https://github.com/ProcursusTeam/Procursus, its iphoneos-arm suite: apt, dpkg, a shell,
// OpenSSH and the rest) unpacked straight into /, where a rootful jailbreak's loader puts it
// on an iPhone. Here the root is a directory of the app's and writable as it is: nothing has
// to be remounted, and ikernel runs ad hoc signed programs, which Procursus's are.
//
//	fwprep jailbreak -root DIR -bootstrap FILE.tar.zst [-password FILE] [-packages "A B"]
//	fwprep jailbreak -root DIR [-password FILE] [-packages "A B"]   (a jailbroken root's)
//	fwprep jailbreak -root DIR -remove
//	fwprep jailbreak -root DIR -status
//
// Installing it:
//   - unpacks the bootstrap without replacing anything the root has (tar -k, as Procursus's
//     own loaders do): the firmware's files stay the firmware's;
//   - keeps the owners and modes the archive gives where ikernel keeps a guest's (the
//     user.idroid.* extended attributes, kernel/darwin.cpp);
//   - lists what it made (jailbreak.files beside the registry), so that -remove takes away
//     what the bootstrap and the packages installed after it added, and nothing of the
//     firmware's;
//   - writes /usr/libexec/idroid-jbinit, which a launchd job runs as root at every boot: the
//     bootstrap's own prep_bootstrap.sh at the first, the password and the packages the app
//     asked for (/private/var/idroid/jailbreak), and the apps of /Applications registered;
//   - puts that job, and the jobs of /Library/LaunchDaemons, into launchd's job cache
//     (ownJobs, launchd.go: this firmware's launchd reads no other).
const (
	jailbreakStamp    = registryDir + "/jailbreak"
	jailbreakManifest = registryDir + "/jailbreak.files"
	jbinitPath        = "usr/libexec/idroid-jbinit"
	jailbreakQueue    = "private/var/idroid/jailbreak"
	// What idroid-installd takes as a request to register the apps of /Applications again
	// (guest/installer/idroid-installd.m).
	rebuildSystemApps = "private/var/mobile/Media/iDroidInbox/.rebuild-system"
)

// Packages are named as Debian names them.
var packageName = regexp.MustCompile(`^[a-z0-9][a-z0-9.+-]*$`)

func jailbreakCmd(args []string) error {
	fl := flag.NewFlagSet("jailbreak", flag.ExitOnError)
	root := fl.String("root", "", "the root")
	bootstrap := fl.String("bootstrap", "", "Procursus's rootful bootstrap (bootstrap-ssh-iphoneos-arm.tar.zst)")
	password := fl.String("password", "", "a file whose first line is the password of mobile and root")
	packages := fl.String("packages", "", "packages for apt to install at the next boot, separated by spaces")
	remove := fl.Bool("remove", false, "take the jailbreak away")
	status := fl.Bool("status", false, "say whether the root is jailbroken")
	fl.Parse(args)
	if *root == "" || fl.NArg() != 0 {
		usage()
	}
	switch {
	case *status:
		st, err := readJailbreakStamp(*root)
		if err != nil {
			fmt.Println("jailbreak none")
			return nil
		}
		fmt.Println("jailbreak", st["bootstrap"], st["installed"])
		return nil
	case *remove:
		return removeJailbreak(*root)
	case *bootstrap != "":
		return installJailbreak(*root, *bootstrap, *password, *packages)
	case *password != "" || *packages != "":
		if !jailbroken(*root) {
			return errors.New("the root is not jailbroken")
		}
		return queueJailbreak(*root, *password, *packages)
	}
	usage()
	return nil
}

// jailbroken says whether a jailbreak was installed into the root.
func jailbroken(root string) bool {
	_, err := os.Stat(filepath.Join(root, jailbreakStamp))
	return err == nil
}

// readJailbreakStamp reads the stamp's lines of key=value: the bootstrap's name and when.
func readJailbreakStamp(root string) (map[string]string, error) {
	b, err := os.ReadFile(filepath.Join(root, jailbreakStamp))
	if err != nil {
		return nil, err
	}
	st := map[string]string{}
	for _, line := range strings.Split(string(b), "\n") {
		if k, v, ok := strings.Cut(line, "="); ok {
			st[k] = v
		}
	}
	return st, nil
}

func installJailbreak(root, archive, password, packages string) error {
	if isWatch(root) {
		return errors.New("only the phone's system can be jailbroken")
	}
	if _, err := os.Stat(filepath.Join(root, "sbin/launchd")); err != nil {
		return fmt.Errorf("no firmware in %s: %w", root, err)
	}
	fmt.Println("step jailbreak")
	if jailbroken(root) {
		// Unpacked once already: what prep_bootstrap.sh did at the first boot (and deleted
		// the script) is not to be done again. The rest is made current.
		fmt.Println("jailbreak: the bootstrap is in place already")
	} else {
		var made []string
		err := unpackBootstrap(root, archive, &made)
		// What was made is listed also when the unpacking stopped part way: -remove takes it.
		if werr := appendManifest(root, made); err == nil {
			err = werr
		}
		if err != nil {
			return err
		}
	}
	if err := os.MkdirAll(filepath.Join(root, registryDir), 0o755); err != nil {
		return err
	}
	if err := writeJbinit(root); err != nil {
		return err
	}
	if err := queueJailbreak(root, password, packages); err != nil {
		return err
	}
	if !jailbroken(root) {
		stamp := fmt.Sprintf("bootstrap=%s\ninstalled=%d\n", filepath.Base(archive), time.Now().Unix())
		if err := writeFileAtomic(filepath.Join(root, jailbreakStamp), []byte(stamp)); err != nil {
			return err
		}
	}
	return ensureOwnJobs(root)
}

// writeJbinit makes the root's idroid-jbinit this fwprep's where it is missing or differs.
// `fwprep jailbreak` writes it, and `fwprep job` (ensureOwnJobs), which the app runs before
// every boot, keeps a jailbroken root's current: the app runs the install only when asked.
func writeJbinit(root string) error {
	jbinit := filepath.Join(root, jbinitPath)
	if b, err := os.ReadFile(jbinit); err == nil && string(b) == jbinitScript {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(jbinit), 0o755); err != nil {
		return err
	}
	if err := writeFileAtomic(jbinit, []byte(jbinitScript)); err != nil {
		return err
	}
	return os.Chmod(jbinit, 0o755)
}

// queueJailbreak leaves what the next boot's idroid-jbinit is to do: the password of mobile
// and root (the first line of a file), and packages for apt to install.
func queueJailbreak(root, password, packages string) error {
	q := filepath.Join(root, jailbreakQueue)
	if err := os.MkdirAll(q, 0o700); err != nil {
		return err
	}
	if password != "" {
		b, err := os.ReadFile(password)
		if err != nil {
			return err
		}
		line, _, _ := strings.Cut(string(b), "\n")
		line = strings.TrimSuffix(line, "\r")
		if line == "" {
			return errors.New("the password is empty")
		}
		p := filepath.Join(q, "password")
		if err := writeFileAtomic(p, []byte(line+"\n")); err != nil {
			return err
		}
		if err := os.Chmod(p, 0o600); err != nil {
			return err
		}
	}
	if packages != "" {
		p := filepath.Join(q, "packages")
		have := map[string]bool{}
		var all []string
		if b, err := os.ReadFile(p); err == nil {
			all = strings.Fields(string(b))
		}
		all = append(all, strings.Fields(packages)...)
		var want []string
		for _, name := range all {
			if !packageName.MatchString(name) {
				return fmt.Errorf("not a package's name: %q", name)
			}
			if !have[name] {
				have[name] = true
				want = append(want, name)
			}
		}
		if err := writeFileAtomic(p, []byte(strings.Join(want, " ")+"\n")); err != nil {
			return err
		}
	}
	return nil
}

// unpackBootstrap unpacks a .tar.zst into the root, leaving every entry the root has as it
// is, and adds what it made to made, as lines "KIND PATH": d, f or l, and the path in the
// root. Progress is the archive's bytes read.
func unpackBootstrap(root, archive string, made *[]string) error {
	f, err := os.Open(archive)
	if err != nil {
		return err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return err
	}
	counted := &countingReader{r: f}
	zr, err := zstd.NewReader(bufio.NewReaderSize(counted, 1<<20))
	if err != nil {
		return fmt.Errorf("%s: %w", archive, err)
	}
	defer zr.Close()
	tr := tar.NewReader(zr)
	next := tick()
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return fmt.Errorf("%s: %w", archive, err)
		}
		select {
		case <-next:
			fmt.Printf("progress %d %d\n", counted.n, info.Size())
			next = tick()
		default:
		}
		if err := unpackEntry(root, h, tr, made); err != nil {
			return fmt.Errorf("%s: %w", h.Name, err)
		}
	}
	fmt.Printf("progress %d %d\n", info.Size(), info.Size())
	return nil
}

type countingReader struct {
	r io.Reader
	n int64
}

func (c *countingReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.n += int64(n)
	return n, err
}

// guestRelative is a guest's path made relative to the root, without ".." past it; "" for
// the root itself.
func guestRelative(name string) string {
	return strings.TrimPrefix(path.Clean("/"+name), "/")
}

// inRoot follows the symbolic links of a guest path's directories as iOS's lookup would,
// inside the root (an absolute link is the root's, never this machine's), and returns the
// path it names relative to the root, its last component not followed. "" is the root.
func inRoot(root, rel string) (string, error) {
	dir, base := path.Split(guestRelative(rel))
	var parts []string
	pending := strings.Split(dir, "/")
	hops := 0
	for len(pending) > 0 {
		c := pending[0]
		pending = pending[1:]
		switch c {
		case "", ".":
			continue
		case "..":
			if len(parts) > 0 {
				parts = parts[:len(parts)-1]
			}
			continue
		}
		at := filepath.Join(root, filepath.FromSlash(path.Join(append(append([]string{}, parts...), c)...)))
		if fi, err := os.Lstat(at); err == nil && fi.Mode()&os.ModeSymlink != 0 {
			if hops++; hops > 40 {
				return "", fmt.Errorf("%s: too many levels of symbolic links", rel)
			}
			target, err := os.Readlink(at)
			if err != nil {
				return "", err
			}
			if strings.HasPrefix(target, "/") {
				parts = nil
			}
			pending = append(strings.Split(target, "/"), pending...)
			continue
		}
		parts = append(parts, c)
	}
	return path.Join(append(parts, base)...), nil
}

// guestExists says whether a guest path names something in the root as iOS's lookup finds
// it, every symbolic link followed inside the root: an absolute link is the root's, never this
// machine's, which os.Stat would follow (Procursus's /bin/sh is a link to /usr/bin/dash, which
// an Android device has none of).
func guestExists(root, rel string) bool {
	for hops := 0; hops <= 40; hops++ {
		r, err := inRoot(root, rel)
		if err != nil {
			return false
		}
		at := filepath.Join(root, filepath.FromSlash(r))
		fi, err := os.Lstat(at)
		if err != nil {
			return false
		}
		if fi.Mode()&os.ModeSymlink == 0 {
			return true
		}
		target, err := os.Readlink(at)
		if err != nil {
			return false
		}
		if !strings.HasPrefix(target, "/") {
			target = path.Join(path.Dir("/"+r), target)
		}
		rel = target
	}
	return false
}

// unpackEntry makes one entry of the archive where the root has nothing of that name.
func unpackEntry(root string, h *tar.Header, r io.Reader, made *[]string) error {
	rel, err := inRoot(root, h.Name)
	if err != nil || rel == "" {
		return err
	}
	host := filepath.Join(root, filepath.FromSlash(rel))
	if _, err := os.Lstat(host); err == nil {
		return nil // the root's own: left as it is
	} else if !os.IsNotExist(err) {
		return err
	}
	if err := makeDirs(root, path.Dir(rel), made); err != nil {
		return err
	}
	perm := uint32(h.Mode) & 0o7777
	switch h.Typeflag {
	case tar.TypeDir:
		if err := os.Mkdir(host, 0o700); err != nil {
			return err
		}
		*made = append(*made, "d "+rel)
		return setGuestAttrs(host, rel, perm, true, h.Uid, h.Gid)
	case tar.TypeReg, tar.TypeRegA:
		out, err := os.OpenFile(host, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
		if err != nil {
			return err
		}
		*made = append(*made, "f "+rel)
		_, err = io.Copy(out, r)
		if cerr := out.Close(); err == nil {
			err = cerr
		}
		if err != nil {
			return err
		}
		return setGuestAttrs(host, rel, perm, false, h.Uid, h.Gid)
	case tar.TypeSymlink:
		// The target is the guest's: it is left as written, and followed in the guest.
		if err := os.Symlink(h.Linkname, host); err != nil {
			return err
		}
		*made = append(*made, "l "+rel)
	case tar.TypeLink:
		target, err := inRoot(root, h.Linkname)
		if err != nil {
			return err
		}
		if err := os.Link(filepath.Join(root, filepath.FromSlash(target)), host); err != nil {
			return err
		}
		*made = append(*made, "f "+rel)
	}
	// Devices and FIFOs: a bootstrap has none, and iOS's are devfs's.
	return nil
}

// makeDirs makes the directories of rel that are missing, as root's with mode 0755.
func makeDirs(root, rel string, made *[]string) error {
	if rel == "." || rel == "" {
		return nil
	}
	host := filepath.Join(root, filepath.FromSlash(rel))
	if _, err := os.Lstat(host); err == nil {
		return nil
	}
	if err := makeDirs(root, path.Dir(rel), made); err != nil {
		return err
	}
	if err := os.Mkdir(host, 0o755); err != nil {
		return err
	}
	*made = append(*made, "d "+rel)
	return nil
}

// guestImmutable is ikernel's is_immutable_system_path: there it reads no owner or mode of a
// file's own; every file is root's, with the mode this machine gives it.
func guestImmutable(rel string) bool {
	for _, p := range []string{"System", "Applications", "usr", "bin", "sbin"} {
		if rel == p || strings.HasPrefix(rel, p+"/") {
			return true
		}
	}
	return false
}

// guestDefaultOwner is ikernel's default_owner: mobile's home is mobile's, the rest root's.
func guestDefaultOwner(rel string) int {
	if rel == "private/var/mobile" || strings.HasPrefix(rel, "private/var/mobile/") {
		return 501
	}
	return 0
}

// setGuestAttrs gives a file the mode and the owner the guest is to see, as ikernel keeps
// them (kernel/darwin.cpp, set_guest_mode and set_owner): this machine's mode is the guest's
// with its owner's read and write (and search, a directory) added, as the app's user must
// have them, the guest's in user.idroid.mode where the two differ; an owner other than the
// path's default in user.idroid.owner.
func setGuestAttrs(host, rel string, perm uint32, dir bool, uid, gid int) error {
	hostPerm := perm | 0o600
	if dir {
		hostPerm = perm | 0o700
	}
	if err := os.Chmod(host, fileMode(hostPerm)); err != nil {
		return err
	}
	if guestImmutable(rel) {
		return nil
	}
	if hostPerm != perm {
		if err := setXattr(host, "user.idroid.mode", []byte{byte(perm), byte(perm >> 8)}); err != nil {
			return err
		}
	}
	if def := guestDefaultOwner(rel); uid != def || gid != def {
		v := make([]byte, 8)
		for i, n := range []uint32{uint32(uid), uint32(gid)} {
			v[4*i], v[4*i+1], v[4*i+2], v[4*i+3] = byte(n), byte(n>>8), byte(n>>16), byte(n>>24)
		}
		if err := setXattr(host, "user.idroid.owner", v); err != nil {
			return err
		}
	}
	return nil
}

// fileMode is a mode's permission bits as os.Chmod takes them.
func fileMode(perm uint32) os.FileMode {
	m := os.FileMode(perm & 0o777)
	if perm&0o4000 != 0 {
		m |= os.ModeSetuid
	}
	if perm&0o2000 != 0 {
		m |= os.ModeSetgid
	}
	if perm&0o1000 != 0 {
		m |= os.ModeSticky
	}
	return m
}

func appendManifest(root string, made []string) error {
	if len(made) == 0 {
		return nil
	}
	p := filepath.Join(root, jailbreakManifest)
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		return err
	}
	f, err := os.OpenFile(p, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0o644)
	if err != nil {
		return err
	}
	_, err = f.WriteString(strings.Join(made, "\n") + "\n")
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	return err
}

// removeJailbreak takes away what the jailbreak added: what the bootstrap made (its list),
// and of what dpkg says its packages installed, what came into being after the jailbreak
// did (a package's file the firmware has too was not made by the bootstrap, which leaves
// such files as they are, so it is left as well, unless a package replaced it after).
// A directory the bootstrap made goes with all that is in it. The firmware's own files are
// left as they are; one a package replaced is not brought back (a firmware install is).
func removeJailbreak(root string) error {
	fmt.Println("step unjailbreak")
	var since int64
	if st, err := readJailbreakStamp(root); err == nil {
		since, _ = strconv.ParseInt(st["installed"], 10, 64)
	}
	dirs := map[string]bool{}   // the bootstrap's directories: away, whatever they hold
	files := map[string]bool{}  // files and links
	listed := map[string]bool{} // packages' directories: away where empty and new
	if b, err := os.ReadFile(filepath.Join(root, jailbreakManifest)); err == nil {
		for _, line := range strings.Split(string(b), "\n") {
			kind, rel, ok := strings.Cut(line, " ")
			if !ok || rel == "" || guestRelative(rel) != rel {
				continue
			}
			if kind == "d" {
				dirs[rel] = true
			} else {
				files[rel] = true
			}
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	if since > 0 {
		lists, _ := filepath.Glob(filepath.Join(root, "Library/dpkg/info/*.list"))
		for _, list := range lists {
			b, err := os.ReadFile(list)
			if err != nil {
				continue
			}
			for _, line := range strings.Split(string(b), "\n") {
				rel, err := inRoot(root, line)
				if err != nil || rel == "" || files[rel] || dirs[rel] {
					continue
				}
				host := filepath.Join(root, filepath.FromSlash(rel))
				fi, err := os.Lstat(host)
				if err != nil {
					continue
				}
				born, exact := created(host)
				if born < since {
					continue
				}
				if fi.IsDir() {
					if exact { // a directory's change time is any entry's coming or going
						listed[rel] = true
					}
				} else {
					files[rel] = true
				}
			}
		}
	}
	under := func(rel string) bool { // in a directory that goes as a whole
		for d := path.Dir(rel); d != "." && d != "/"; d = path.Dir(d) {
			if dirs[d] {
				return true
			}
		}
		return false
	}
	for rel := range files {
		if under(rel) {
			continue
		}
		if err := os.Remove(filepath.Join(root, filepath.FromSlash(rel))); err != nil && !os.IsNotExist(err) {
			return err
		}
	}
	for _, rel := range deepestFirst(dirs) {
		if under(rel) {
			continue
		}
		if err := os.RemoveAll(filepath.Join(root, filepath.FromSlash(rel))); err != nil {
			return err
		}
	}
	for _, rel := range deepestFirst(listed) {
		os.Remove(filepath.Join(root, filepath.FromSlash(rel))) // only where empty
	}
	for _, p := range []string{jbinitPath, jailbreakStamp, jailbreakManifest} {
		if err := os.Remove(filepath.Join(root, p)); err != nil && !os.IsNotExist(err) {
			return err
		}
	}
	if err := os.RemoveAll(filepath.Join(root, jailbreakQueue)); err != nil {
		return err
	}
	// The apps that were in /Applications leave LaunchServices at the next boot.
	if _, err := os.Stat(filepath.Dir(filepath.Join(root, rebuildSystemApps))); err == nil {
		if err := touch(filepath.Join(root, rebuildSystemApps)); err != nil {
			return err
		}
	}
	return ensureOwnJobs(root)
}

func deepestFirst(set map[string]bool) []string {
	all := make([]string, 0, len(set))
	for rel := range set {
		all = append(all, rel)
	}
	sort.Slice(all, func(i, j int) bool {
		if di, dj := strings.Count(all[i], "/"), strings.Count(all[j], "/"); di != dj {
			return di > dj
		}
		return all[i] < all[j]
	})
	return all
}

// What launchd runs as root at every boot of a jailbroken root (the job dev.idroid.jailbreak,
// launchd.go). Its log is /private/var/idroid/jailbreak/jbinit.log.
const jbinitScript = `#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# iDroid's rootful jailbreak, at every boot: launchd runs this as root (the job
# dev.idroid.jailbreak), and fwprep wrote it (tools/fwprep/jailbreak.go): Procursus's own
# preparation of its bootstrap once, then what the app asked for, then the apps of
# /Applications registered with LaunchServices where they changed.
PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export PATH
Q=/private/var/idroid/jailbreak
mkdir -p "$Q"
exec >>"$Q/jbinit.log" 2>&1
echo "== $(date)"

if [ -f /prep_bootstrap.sh ]; then
	# The password is the one the app gives (below), not asked for on the screen.
	NO_PASSWORD_PROMPT=1 /bin/sh /prep_bootstrap.sh
	rm -f /prep_bootstrap.sh
	: >"$Q/prepared-2"
elif [ ! -f "$Q/prepared-2" ]; then
	# A root prepared before iDroid ran scripts (#!) lost every one of these to ENOEXEC (no
	# _apt user, no shells in /etc/shells), and its prep_bootstrap.sh is gone: its steps
	# again, which each mind being run twice.
	/usr/libexec/firmware
	/usr/sbin/pwd_mkdb -p /etc/master.passwd >/dev/null 2>&1
	/Library/dpkg/info/debianutils.postinst configure 99999
	for p in apt dash zsh bash vi; do
		/Library/dpkg/info/$p.postinst configure 999999
	done
	/Library/dpkg/info/openssh-server.extrainst_ install
	/usr/sbin/pwd_mkdb -p /etc/master.passwd
	/usr/bin/chsh -s /usr/bin/zsh mobile
	/usr/bin/chsh -s /usr/bin/zsh root
	: >"$Q/prepared-2"
fi

# The login shell, which terminal apps start through login(1), is Procursus's, zsh. An
# earlier iDroid made it dash (shell-1) while ikernel delivered no signals, which zsh waits
# for its jobs with: once (shell-2), where it is still that dash, zsh again. chsh
# afterwards is the user's.
if [ -f "$Q/shell-1" ] && [ ! -f "$Q/shell-2" ]; then
	for u in mobile root; do
		[ "$(grep "^$u:" /etc/passwd | cut -d: -f7)" = /bin/sh ] && /usr/bin/chsh -s /usr/bin/zsh "$u"
	done
	: >"$Q/shell-2"
fi

# iOS has one LC_CTYPE, UTF-8's. The names terminal apps give LANG (en_US.UTF-8) take it,
# as on macOS, where theirs are links to it: where setlocale(LC_CTYPE) fails, readline
# (bash) dies at its start (_rl_init_locale's strlen of NULL).
for l in C en_US en_GB en_AU en_CA en_IN de_DE de_AT de_CH fr_FR fr_CA fr_CH es_ES es_MX \
	it_IT pt_BR pt_PT nl_NL sv_SE da_DK fi_FI nb_NO pl_PL cs_CZ sk_SK hu_HU ro_RO hr_HR \
	ru_RU uk_UA el_GR tr_TR he_IL ar_SA hi_IN th_TH vi_VN id_ID ms_MY ja_JP ko_KR zh_CN \
	zh_TW zh_HK; do
	d=/usr/share/locale/$l.UTF-8
	[ -e "$d/LC_CTYPE" ] || { mkdir -p "$d" && ln -sf ../UTF-8/LC_CTYPE "$d/LC_CTYPE"; }
done

if [ -s "$Q/password" ]; then
	/usr/sbin/pw usermod 501 -h 0 <"$Q/password" &&
		/usr/sbin/pw usermod 0 -h 0 <"$Q/password" &&
		rm -f "$Q/password"
fi

apt_get() {
	DEBIAN_FRONTEND=noninteractive apt-get "$@" </dev/null
}

# While a dependency of what is installed is missing, apt installs nothing ("Unmet
# dependencies. Try 'apt --fix-broken install'"): mend that first, as apt says. Where apt
# will not choose, a dependency on a virtual package more than one package provides (the
# bootstrap's libkrw0 wants a libkrw0-plugin, which a jailbreak's own package gives), the
# first provider apt can install with what is here.
mend() {
	apt-get check >/dev/null 2>&1 && return 0
	echo "mending: $(apt-get check 2>&1 | grep 'Depends:' | tr -s ' ' | tr '\n' ';')"
	apt_get install -y -f && return 0
	for dep in $(apt-get check 2>&1 | sed -n 's/.*Depends: \([^ ]*\).*/\1/p' | sort -u); do
		for p in $(apt-cache showpkg "$dep" 2>/dev/null | sed '1,/^Reverse Provides:/d' | cut -d' ' -f1 | sort -u); do
			if apt-get install -s -y -f "$p" </dev/null >/dev/null 2>&1; then
				echo "mending: $dep from $p"
				apt_get install -y -f "$p" && break
			fi
		done
	done
	apt-get check >/dev/null 2>&1
}

if [ -s "$Q/packages" ]; then
	# The network can come up a while after the boot.
	tries=0
	until apt_get update; do
		tries=$((tries + 1))
		[ "$tries" -ge 20 ] && break
		sleep 15
	done
	mend
	if apt_get install -y -f $(cat "$Q/packages"); then
		rm -f "$Q/packages"
	fi
fi

# The apps of /Applications, where they changed: uicache registers each, and idroid-installd
# rebuilds the database of the system's apps (which takes in /Applications) where iOS's
# LaunchServices does not take uicache's word.
apps="$(ls -1 /Applications | cksum)"
if [ "$apps" != "$(cat "$Q/applications" 2>/dev/null)" ]; then
	uicache -a
	inbox=/private/var/mobile/Media/iDroidInbox
	if [ -d "$inbox" ]; then
		: >"$inbox/.rebuild-system"
		if [ -p "$inbox/.wake" ]; then
			# The daemon holds the FIFO open; were it not running, the write would wait.
			echo >"$inbox/.wake" &
			waker=$!
			sleep 5
			kill "$waker" 2>/dev/null
		fi
	fi
	echo "$apps" >"$Q/applications"
fi
echo "done"
`
